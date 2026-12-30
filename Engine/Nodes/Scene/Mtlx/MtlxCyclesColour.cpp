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

#include "MtlxCyclesColour.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXCYCLESCOLOUR_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#ifdef NATRON_MTLXCYCLESCOLOUR_CPP_RESTORE_EMIT
#undef NATRON_MTLXCYCLESCOLOUR_CPP_RESTORE_EMIT
#define emit
#endif

#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesOps.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

using namespace MtlxCyclesOps;

namespace {
// MaterialX's own threshold for a divisor that counts as zero.
const float kEpsilon = 1e-8f;

const Op kAdd = { "add", "add", false, 0.f };
const Op kSubtract = { "subtract", "subtract", false, 0.f };
const Op kMultiply = { "multiply", "multiply", false, 0.f };
const Op kDivide = { "divide", "divide", true, 0.f };
const Op kAbsolute = { "absolute", "absolute", false, 0.f };
// A float that is 1 where the operand exceeds the threshold, applied per component.
const Op kAboveEpsilon = { "greater_than", nullptr, false, kEpsilon };

const char* const kNoNativeForm = "no native form for this variant";

const std::set<std::string>&
families()
{
    static const std::set<std::string> names = {
        "extract", "combine2", "combine3", "combine4", "dot", "convert", "mix", "remap", "luminance", "rgbtohsv",
        "hsvtorgb", "premult", "unpremult", "burn", "dodge", "screen", "difference", "plus", "minus",
        "disjointover", "over", "in", "out", "mask", "matte", "inside", "outside"
    };
    return names;
}

bool
kindOf(const std::string& type,
       Kind* kind)
{
    static const std::map<std::string, Kind> kinds = {
        { "float", Kind::Float }, { "integer", Kind::Float }, { "boolean", Kind::Float }, { "vector2", Kind::Vector2 }, { "vector3", Kind::Vector3 }, { "color3", Kind::Colour3 }, { "vector4", Kind::Vector4 }, { "color4", Kind::Colour4 }
    };
    const auto it = kinds.find(type);
    if (it == kinds.end()) {
        return false;
    }
    *kind = it->second;
    return true;
}

Value
one(Math& m,
    Kind k)
{
    return m.broadcast(constant(1.f), k);
}

Value
subtract(Math& m,
         Kind k,
         const Value& a,
         const Value& b)
{
    return m.apply(kSubtract, k, { a, b }, "diff");
}

Value
add(Math& m,
    Kind k,
    const Value& a,
    const Value& b)
{
    return m.apply(kAdd, k, { a, b }, "sum");
}

Value
times(Math& m,
      Kind k,
      const Value& a,
      const Value& b)
{
    return m.apply(kMultiply, k, { a, b }, "product");
}

// A value of kind k scaled by a float.
Value
scaled(Math& m,
       Kind k,
       const Value& v,
       const Value& factor)
{
    if (k == Kind::Float) {
        return m.fmath("multiply", "scaled", v, factor);
    }
    return m.scale(k, v, factor);
}

// a + (b - a) * f for a float f.
Value
lerp(Math& m,
     Kind k,
     const Value& a,
     const Value& b,
     const Value& f)
{
    return m.select(k, a, b, f);
}

// Zeroes a component of value wherever gate is not above the threshold.
Value
gated(Math& m,
      Kind k,
      const Value& value,
      const Value& gate)
{
    return times(m, k, value, m.apply(kAboveEpsilon, k, { m.apply(kAbsolute, k, { gate }, "magnitude") }, "open"));
}

bool
expandPass(MtlxExpansion& e,
           Kind kind)
{
    Math m(e);
    return m.finish(m.in("in", kind));
}

bool
expandExtract(MtlxExpansion& e,
              Kind kind)
{
    Math m(e);
    const Value v = m.in("in", kind);
    const auto index = e.source().parameters.find("index");
    if (!v.valid || e.source().connections.count("index") || index == e.source().parameters.end()) {
        return e.fail("a connected channel index has no native form");
    }
    int channel = 0;
    const VtValue& value = index->second.value;
    if (value.IsHolding<int>()) {
        channel = value.UncheckedGet<int>();
    } else if (value.IsHolding<float>()) {
        channel = static_cast<int>(value.UncheckedGet<float>());
    }
    if (channel < 0 || channel >= mtlxCyclesComponentCount(kind)) {
        return e.fail("the channel index is outside the value");
    }
    Value parts[4];
    if (!mtlxCyclesComponents(e, "split", v, parts)) {
        return e.fail("the value cannot be split into channels");
    }
    return m.finish(parts[channel]);
}

bool
expandCombine(MtlxExpansion& e,
              Kind kind,
              const std::string& category,
              bool wideAndFloat)
{
    Math m(e);
    Value parts[4];
    if (wideAndFloat) {
        return m.finish(Math::joinWide(kind, m.in("in1", mainKind(kind)), m.in("in2", Kind::Float)));
    }
    if (category == "combine2" && isWide(kind)) {
        Value low[4];
        Value high[4];
        if (!mtlxCyclesComponents(e, "low", m.in("in1", Kind::Vector2), low) || !mtlxCyclesComponents(e, "high", m.in("in2", Kind::Vector2), high)) {
            return m.finish(Value());
        }
        parts[0] = low[0];
        parts[1] = low[1];
        parts[2] = high[0];
        parts[3] = high[1];
    } else {
        const char* const names[4] = { "in1", "in2", "in3", "in4" };
        for (int i = 0; i < mtlxCyclesComponentCount(kind); ++i) {
            parts[i] = m.in(names[i], Kind::Float);
        }
    }
    return m.finish(mtlxCyclesCombine(e, "joined", kind, parts));
}

bool
expandMix(MtlxExpansion& e,
          Kind kind,
          Kind mixKind)
{
    Math m(e);
    const Value fg = m.in("fg", kind);
    const Value bg = m.in("bg", kind);
    const Value f = m.in("mix", mixKind);
    if (!fg.valid || !bg.valid || !f.valid) {
        return m.finish(Value());
    }
    return m.finish(m.lanes(kind, [&](Kind k, auto pick) {
        if (mixKind == Kind::Float) {
            return lerp(m, k, pick(bg), pick(fg), f);
        }
        const Value background = pick(bg);
        return add(m, k, background, times(m, k, subtract(m, k, pick(fg), background), pick(f)));
    }));
}

bool
expandRemap(MtlxExpansion& e,
            Kind kind,
            Kind boundKind)
{
    Math m(e);
    const Value v = m.in("in", kind);
    const Value inLow = m.in("inlow", boundKind);
    const Value inHigh = m.in("inhigh", boundKind);
    const Value outLow = m.in("outlow", boundKind);
    const Value outHigh = m.in("outhigh", boundKind);
    if (!v.valid || !inLow.valid || !inHigh.valid || !outLow.valid || !outHigh.valid) {
        return m.finish(Value());
    }
    return m.finish(m.lanes(kind, [&](Kind k, auto pick) {
        const auto bound = [&](const Value& b) { return boundKind == Kind::Float ? m.broadcast(pick(b), k) : pick(b); };
        const Value low = bound(inLow);
        const Value offset = subtract(m, k, pick(v), low);
        const Value span = subtract(m, k, bound(outHigh), bound(outLow));
        const Value width = subtract(m, k, bound(inHigh), low);
        return add(m, k, m.apply(kDivide, k, { times(m, k, offset, span), width }, "ratio"), bound(outLow));
    }));
}

Value
brightness(Math& m,
           const Value& colour,
           const Value& coefficients)
{
    return m.vmath("dot_product", "luma", Kind::Colour3, colour, coefficients, Value(), true);
}

bool
expandLuminance(MtlxExpansion& e,
                Kind kind)
{
    Math m(e);
    const Value v = m.in("in", kind);
    const Value coefficients = m.in("lumacoeffs", Kind::Colour3);
    if (!v.valid || !coefficients.valid) {
        return m.finish(Value());
    }
    const Value grey = m.broadcast(brightness(m, Math::mainOf(v), coefficients), Kind::Colour3);
    return m.finish(isWide(kind) ? Math::joinWide(kind, grey, Math::alphaOf(v)) : grey);
}

// A connected output of a node that has several, which mtlxCyclesEmit names by one.
Value
channelOf(const MtlxConnection& first,
          const char* output)
{
    MtlxConnection connection = first;
    connection.output = output;
    return mtlxCyclesConnected(Kind::Float, connection);
}

bool
expandHsv(MtlxExpansion& e,
          Kind kind,
          bool toRgb)
{
    Math m(e);
    const Value v = m.in("in", kind);
    if (!v.valid) {
        return m.finish(Value());
    }
    const Value main = Math::mainOf(v);
    Value result;
    if (toRgb) {
        Value parts[4];
        if (!mtlxCyclesComponents(e, "split", main, parts)) {
            return m.finish(Value());
        }
        MtlxNode node = mtlxCyclesNode("combine_color");
        mtlxCyclesSetEnum(node, "color_type", "hsv");
        mtlxCyclesSet(node, "r", parts[0]);
        mtlxCyclesSet(node, "g", parts[1]);
        mtlxCyclesSet(node, "b", parts[2]);
        result = mtlxCyclesConnected(Kind::Colour3, mtlxCyclesEmit(e, "rgb", std::move(node), "color"));
    } else {
        MtlxNode node = mtlxCyclesNode("separate_color");
        mtlxCyclesSetEnum(node, "color_type", "hsv");
        mtlxCyclesSet(node, "color", main);
        const MtlxConnection first = mtlxCyclesEmit(e, "hsv", std::move(node), "r");
        const Value parts[4] = { channelOf(first, "r"), channelOf(first, "g"), channelOf(first, "b"), Value() };
        result = mtlxCyclesCombine(e, "hsv_join", Kind::Colour3, parts);
    }
    return m.finish(isWide(kind) ? Math::joinWide(kind, result, Math::alphaOf(v)) : result);
}

bool
expandPremult(MtlxExpansion& e,
              bool premultiply)
{
    Math m(e);
    const Value v = m.in("in", Kind::Colour4);
    if (!v.valid) {
        return m.finish(Value());
    }
    const Value alpha = Math::alphaOf(v);
    const Value factor = premultiply ? alpha : m.fmath("divide", "inverse", constant(1.f), alpha);
    return m.finish(Math::joinWide(Kind::Colour4, m.scale(Kind::Colour3, Math::mainOf(v), factor), alpha));
}

enum class Blend {
    Plus,
    Minus,
    Difference,
    Screen,
    Burn,
    Dodge
};

Value
blendLane(Math& m,
          Blend blend,
          Kind k,
          const Value& fg,
          const Value& bg,
          const Value& f)
{
    switch (blend) {
    case Blend::Plus:
        return add(m, k, bg, scaled(m, k, fg, f));
    case Blend::Minus:
        return subtract(m, k, bg, scaled(m, k, fg, f));
    case Blend::Difference:
        return lerp(m, k, bg, m.apply(kAbsolute, k, { subtract(m, k, bg, fg) }, "distance"), f);
    case Blend::Screen: {
        const Value product = times(m, k, fg, bg);
        return lerp(m, k, bg, subtract(m, k, add(m, k, fg, bg), product), f);
    }
    case Blend::Burn: {
        const Value ratio = m.apply(kDivide, k, { subtract(m, k, one(m, k), bg), fg }, "ratio");
        return gated(m, k, lerp(m, k, bg, subtract(m, k, one(m, k), ratio), f), fg);
    }
    case Blend::Dodge: {
        const Value open = subtract(m, k, one(m, k), fg);
        return gated(m, k, lerp(m, k, bg, m.apply(kDivide, k, { bg, open }, "ratio"), f), open);
    }
    }
    return Value();
}

bool
expandBlend(MtlxExpansion& e,
            Blend blend,
            Kind kind)
{
    Math m(e);
    const Value fg = m.in("fg", kind);
    const Value bg = m.in("bg", kind);
    const Value f = m.in("mix", Kind::Float);
    if (!fg.valid || !bg.valid || !f.valid) {
        return m.finish(Value());
    }
    return m.finish(m.lanes(kind, [&](Kind k, auto pick) { return blendLane(m, blend, k, pick(fg), pick(bg), f); }));
}

bool
expandMask(MtlxExpansion& e,
           Kind kind,
           bool inverted)
{
    Math m(e);
    const Value v = m.in("in", kind);
    const Value mask = m.in("mask", Kind::Float);
    if (!v.valid || !mask.valid) {
        return m.finish(Value());
    }
    const Value factor = inverted ? m.fmath("subtract", "remaining", constant(1.f), mask) : mask;
    return m.finish(m.lanes(kind, [&](Kind k, auto pick) { return scaled(m, k, pick(v), factor); }));
}

enum class Composite {
    Over,
    In,
    Out,
    Mask,
    Matte,
    DisjointOver
};

bool
expandComposite(MtlxExpansion& e,
                Composite op)
{
    Math m(e);
    const Value fg = m.in("fg", Kind::Colour4);
    const Value bg = m.in("bg", Kind::Colour4);
    const Value f = m.in("mix", Kind::Float);
    if (!fg.valid || !bg.valid || !f.valid) {
        return m.finish(Value());
    }
    const Value fgm = Math::mainOf(fg);
    const Value bgm = Math::mainOf(bg);
    const Value fga = Math::alphaOf(fg);
    const Value bga = Math::alphaOf(bg);
    const Value unit = constant(1.f);
    Value main;
    Value alpha;
    switch (op) {
    case Composite::Over: {
        const Value cover = m.fmath("subtract", "cover", unit, fga);
        main = add(m, Kind::Colour3, fgm, m.scale(Kind::Colour3, bgm, cover));
        alpha = m.fmath("multiply_add", "alpha", bga, cover, fga);
        break;
    }
    case Composite::In:
        main = m.scale(Kind::Colour3, fgm, bga);
        alpha = m.fmath("multiply", "alpha", fga, bga);
        break;
    case Composite::Out: {
        const Value open = m.fmath("subtract", "open", unit, bga);
        main = m.scale(Kind::Colour3, fgm, open);
        alpha = m.fmath("multiply", "alpha", fga, open);
        break;
    }
    case Composite::Mask:
        main = m.scale(Kind::Colour3, bgm, fga);
        alpha = m.fmath("multiply", "alpha", bga, fga);
        break;
    case Composite::Matte: {
        const Value cover = m.fmath("subtract", "cover", unit, fga);
        main = lerp(m, Kind::Colour3, bgm, fgm, fga);
        alpha = m.fmath("multiply_add", "alpha", bga, cover, fga);
        break;
    }
    case Composite::DisjointOver: {
        const Value summed = m.fmath("add", "summed", fga, bga);
        const Value overflow = m.fmath("greater_than", "overflow", summed, unit);
        const Value share = m.fmath("divide", "share", m.fmath("subtract", "cover", unit, fga), bga);
        const Value beyond = gated(m, Kind::Float, constant(1.f), bga);
        const Value placed = add(m, Kind::Colour3, fgm, m.scale(Kind::Colour3, bgm, share));
        const Value limited = m.scale(Kind::Colour3, placed, beyond);
        main = lerp(m, Kind::Colour3, add(m, Kind::Colour3, fgm, bgm), limited, overflow);
        alpha = m.fmath("minimum", "alpha", summed, unit);
        break;
    }
    }
    return m.finish(Math::joinWide(Kind::Colour4, lerp(m, Kind::Colour3, bgm, main, f), lerp(m, Kind::Float, bga, alpha, f)));
}

struct Entry {
    std::string name;
    MtlxExpandFn expand;
    std::string reason;
};

MtlxExpandFn
build(const std::string& category,
      const MaterialX::NodeDefPtr& def,
      std::string* reason)
{
    Kind kind = Kind::Float;
    if (!kindOf(def->getType(), &kind)) {
        *reason = "this type has no Cycles socket";
        return nullptr;
    }
    const auto inputType = [&](const char* name, Kind* out) {
        const MaterialX::InputPtr input = def->getActiveInput(name);
        return input && kindOf(input->getType(), out);
    };
    Kind second = Kind::Float;
    if (category == "dot") {
        return [kind](MtlxExpansion& e) { return expandPass(e, kind); };
    }
    if (category == "convert") {
        Kind source = Kind::Float;
        if (kind != Kind::Float || !inputType("in", &source) || source != Kind::Float) {
            return nullptr;
        }
        return [](MtlxExpansion& e) { return expandPass(e, Kind::Float); };
    }
    if (category == "extract") {
        Kind source = Kind::Float;
        if (!inputType("in", &source)) {
            *reason = "matrices have no Cycles socket";
            return nullptr;
        }
        return [source](MtlxExpansion& e) { return expandExtract(e, source); };
    }
    if (category == "combine2" || category == "combine3" || category == "combine4") {
        Kind first = Kind::Float;
        const bool splitWide = category == "combine2" && isWide(kind) && inputType("in1", &first) && isWide(kind) && first == mainKind(kind);
        return [kind, category, splitWide](MtlxExpansion& e) { return expandCombine(e, kind, category, splitWide); };
    }
    if (category == "mix") {
        if (!inputType("mix", &second)) {
            return nullptr;
        }
        return [kind, second](MtlxExpansion& e) { return expandMix(e, kind, second); };
    }
    if (category == "remap") {
        if (!inputType("inlow", &second)) {
            return nullptr;
        }
        return [kind, second](MtlxExpansion& e) { return expandRemap(e, kind, second); };
    }
    if (category == "luminance") {
        return [kind](MtlxExpansion& e) { return expandLuminance(e, kind); };
    }
    if (category == "rgbtohsv" || category == "hsvtorgb") {
        const bool toRgb = category == "hsvtorgb";
        return [kind, toRgb](MtlxExpansion& e) { return expandHsv(e, kind, toRgb); };
    }
    if (category == "premult" || category == "unpremult") {
        const bool premultiply = category == "premult";
        return [premultiply](MtlxExpansion& e) { return expandPremult(e, premultiply); };
    }
    static const std::map<std::string, Blend> blends = {
        { "plus", Blend::Plus }, { "minus", Blend::Minus }, { "difference", Blend::Difference }, { "screen", Blend::Screen }, { "burn", Blend::Burn }, { "dodge", Blend::Dodge }
    };
    const auto blend = blends.find(category);
    if (blend != blends.end()) {
        const Blend which = blend->second;
        return [which, kind](MtlxExpansion& e) { return expandBlend(e, which, kind); };
    }
    if (category == "inside" || category == "outside") {
        const bool inverted = category == "outside";
        return [kind, inverted](MtlxExpansion& e) { return expandMask(e, kind, inverted); };
    }
    static const std::map<std::string, Composite> composites = {
        { "over", Composite::Over }, { "in", Composite::In }, { "out", Composite::Out }, { "mask", Composite::Mask }, { "matte", Composite::Matte }, { "disjointover", Composite::DisjointOver }
    };
    const auto composite = composites.find(category);
    if (composite != composites.end()) {
        const Composite which = composite->second;
        return [which](MtlxExpansion& e) { return expandComposite(e, which); };
    }
    *reason = kNoNativeForm;
    return nullptr;
}

std::vector<Entry>
enumerate()
{
    std::vector<Entry> entries;
    for (const MaterialX::NodeDefPtr& nodeDef : MtlxLibrary::standard().document()->getNodeDefs()) {
        const std::string category = nodeDef->getNodeString();
        const std::string type = nodeDef->getType();
        const bool shader = type.size() >= 6 && type.compare(type.size() - 6, 6, "shader") == 0;
        if (!families().count(category) || shader || !nodeDef->getNamespace().empty() || MtlxLibrary::graphImplementation(nodeDef) || type == "BSDF" || type == "EDF" || type == "VDF") {
            continue;
        }
        Entry entry;
        entry.name = nodeDef->getQualifiedName(nodeDef->getName());
        entry.expand = build(category, nodeDef, &entry.reason);
        if (!entry.expand && entry.reason.empty()) {
            entry.reason = kNoNativeForm;
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}
} // anon namespace

void
mapMtlxCyclesColour(MtlxBackend& backend)
{
    for (Entry& entry : enumerate()) {
        if (!entry.expand || backend.mapping(entry.name)) {
            continue;
        }
        MtlxNodeMapping mapping;
        mapping.expand = std::move(entry.expand);
        backend.map(entry.name, std::move(mapping));
    }
}

std::vector<MtlxCyclesColourUnsupported>
mtlxCyclesColourUnsupported()
{
    std::vector<MtlxCyclesColourUnsupported> list;
    for (const Entry& entry : enumerate()) {
        if (!entry.expand) {
            list.push_back(MtlxCyclesColourUnsupported { entry.name, entry.reason });
        }
    }
    return list;
}

NATRON_NAMESPACE_EXIT
