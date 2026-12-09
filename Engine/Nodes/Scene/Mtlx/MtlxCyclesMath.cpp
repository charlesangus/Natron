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

#include "MtlxCyclesMath.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <utility>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXCYCLESMATH_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#ifdef NATRON_MTLXCYCLESMATH_CPP_RESTORE_EMIT
#undef NATRON_MTLXCYCLESMATH_CPP_RESTORE_EMIT
#define emit
#endif

#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesOps.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

using namespace MtlxCyclesOps;

namespace {
const float kRadiansPerDegree = 0.017453292519943295f;

// Cycles' logarithm node takes the base as its second operand.
const float kEulerNumber = 2.7182818284590452f;

const char* const kMatrixReason = "matrices have no Cycles socket";

const std::map<std::string, Op>&
operations()
{
    static const std::map<std::string, Op> ops = {
        { "add", { "add", "add", false, 0.f } },
        { "subtract", { "subtract", "subtract", false, 0.f } },
        { "multiply", { "multiply", "multiply", false, 0.f } },
        { "divide", { "divide", "divide", false, 0.f } },
        // MaterialX's modulo is floored; vector math's is truncated.
        { "modulo", { "floored_modulo", nullptr, false, 0.f } },
        { "power", { "power", "power", true, 0.f } },
        { "min", { "minimum", "minimum", false, 0.f } },
        { "max", { "maximum", "maximum", false, 0.f } },
        { "absval", { "absolute", "absolute", false, 0.f } },
        { "floor", { "floor", "floor", false, 0.f } },
        { "ceil", { "ceil", "ceil", false, 0.f } },
        { "round", { "round", "round", false, 0.f } },
        { "sign", { "sign", "sign", false, 0.f } },
        { "fract", { "fraction", "fraction", false, 0.f } },
        { "sin", { "sine", "sine", false, 0.f } },
        { "cos", { "cosine", "cosine", true, 0.f } },
        { "tan", { "tangent", "tangent", false, 0.f } },
        { "asin", { "arcsine", nullptr, false, 0.f } },
        { "acos", { "arccosine", nullptr, false, 0.f } },
        { "atan2", { "arctan2", nullptr, false, 0.f } },
        { "sqrt", { "sqrt", nullptr, false, 0.f } },
        { "ln", { "logarithm", nullptr, false, kEulerNumber } },
        { "exp", { "exponent", nullptr, false, 0.f } },
    };
    return ops;
}

const std::set<std::string>&
families()
{
    static const std::set<std::string> names = {
        "add", "subtract", "multiply", "divide", "modulo", "power", "min", "max", "absval", "floor", "ceil", "round",
        "sign", "fract", "sin", "cos", "tan", "asin", "acos", "atan2", "sqrt", "ln", "exp", "clamp", "invert",
        "smoothstep", "normalize", "magnitude", "dotproduct", "crossproduct", "rotate2d", "rotate3d",
        "transformpoint", "transformvector", "transformnormal", "transformmatrix", "determinant", "invertmatrix",
        "transpose", "creatematrix", "ifgreater", "ifgreatereq", "ifequal", "switch",
        "and", "or", "not"
    };
    return names;
}

bool
expandBinary(MtlxExpansion& e,
             const Op& op,
             Kind kind,
             Kind second)
{
    Math m(e);
    const Value in1 = m.in("in1", kind);
    const Value in2 = m.in("in2", second);
    if (!in1.valid || !in2.valid) {
        return m.finish(Value());
    }
    return m.finish(m.lanes(kind, [&](Kind k, auto pick) {
        const Value a = pick(in1);
        Value b = pick(in2);
        if (second == Kind::Float && k != Kind::Float) {
            if (std::string(op.math) == "multiply") {
                return m.scale(k, a, b);
            }
            b = m.broadcast(b, k);
        }
        return m.apply(op, k, { a, b }, "op");
    }));
}

bool
expandUnary(MtlxExpansion& e,
            const Op& op,
            Kind kind)
{
    Math m(e);
    const Value v = m.in("in", kind);
    return m.finish(m.lanes(kind, [&](Kind k, auto pick) { return m.apply(op, k, { pick(v) }, "op"); }));
}

bool
expandAtan2(MtlxExpansion& e,
            const Op& op,
            Kind kind)
{
    Math m(e);
    const Value y = m.in("iny", kind);
    const Value x = m.in("inx", kind);
    return m.finish(m.lanes(kind, [&](Kind k, auto pick) { return m.apply(op, k, { pick(y), pick(x) }, "op"); }));
}

bool
expandInvert(MtlxExpansion& e,
             Kind kind,
             Kind amountKind)
{
    Math m(e);
    const Value v = m.in("in", kind);
    const Value amount = m.in("amount", amountKind);
    if (!v.valid || !amount.valid) {
        return m.finish(Value());
    }
    return m.finish(m.lanes(kind, [&](Kind k, auto pick) {
        const Value spread = amountKind == Kind::Float ? m.broadcast(pick(amount), k) : pick(amount);
        return m.apply(operations().at("subtract"), k, { spread, pick(v) }, "op");
    }));
}

bool
expandClamp(MtlxExpansion& e,
            Kind kind,
            Kind boundKind)
{
    Math m(e);
    const Value v = m.in("in", kind);
    const Value low = m.in("low", boundKind);
    const Value high = m.in("high", boundKind);
    if (!v.valid || !low.valid || !high.valid) {
        return m.finish(Value());
    }
    return m.finish(m.lanes(kind, [&](Kind k, auto pick) {
        if (k == Kind::Float) {
            return m.fclamp(pick(v), pick(low), pick(high));
        }
        const Value lo = boundKind == Kind::Float ? m.broadcast(pick(low), k) : pick(low);
        const Value hi = boundKind == Kind::Float ? m.broadcast(pick(high), k) : pick(high);
        const Value floored = m.apply(operations().at("max"), k, { pick(v), lo }, "low");
        return m.apply(operations().at("min"), k, { floored, hi }, "high");
    }));
}

// Cycles' smoothstep range type folds wrongly when every input is constant, so the curve is spelled
// out in math nodes.
bool
expandSmoothstep(MtlxExpansion& e)
{
    Math m(e);
    const Value x = m.in("in", Kind::Float);
    const Value low = m.in("low", Kind::Float);
    const Value high = m.in("high", Kind::Float);
    if (!x.valid || !low.valid || !high.valid) {
        return m.finish(Value());
    }
    const Value ratio = m.fmath("divide", "ratio", m.fmath("subtract", "offset", x, low), m.fmath("subtract", "width", high, low));
    const Value t = m.fclamp(ratio, constant(0.f), constant(1.f));
    const Value falloff = m.fmath("multiply_add", "falloff", t, constant(-2.f), constant(3.f));
    const Value curve = m.fmath("multiply", "smooth", m.fmath("multiply", "square", t, t), falloff);
    // MaterialX tests the high edge first, so an inverted range is a step at high rather than a reversed curve.
    const Value ordered = m.fmath("greater_than", "ordered", high, low);
    const Value step = m.fmath("subtract", "step", constant(1.f), m.fmath("less_than", "below", x, high));
    return m.finish(m.select(Kind::Float, step, curve, ordered));
}

bool
expandNormalize(MtlxExpansion& e,
                Kind kind)
{
    Math m(e);
    const Value v = m.in("in", kind);
    if (!v.valid) {
        return m.finish(Value());
    }
    if (!isWide(kind)) {
        return m.finish(m.vmath("normalize", "normalized", kind, v));
    }
    const Value length = m.wideLength(v);
    const Value inverse = m.fmath("divide", "inverse", constant(1.f), length);
    return m.finish(Math::joinWide(kind, m.scale(mainKind(kind), Math::mainOf(v), inverse), m.fmath("multiply", "alpha", Math::alphaOf(v), inverse)));
}

bool
expandMagnitude(MtlxExpansion& e,
                Kind kind)
{
    Math m(e);
    const Value v = m.in("in", kind);
    if (!v.valid) {
        return m.finish(Value());
    }
    return m.finish(isWide(kind) ? m.wideLength(v) : m.vmath("length", "length", kind, v, Value(), Value(), true));
}

bool
expandDot(MtlxExpansion& e,
          Kind kind)
{
    Math m(e);
    const Value a = m.in("in1", kind);
    const Value b = m.in("in2", kind);
    if (!a.valid || !b.valid) {
        return m.finish(Value());
    }
    if (isWide(kind)) {
        return m.finish(m.wideDot(a, b));
    }
    return m.finish(m.vmath("dot_product", "dot", kind, a, b, Value(), true));
}

bool
expandCross(MtlxExpansion& e)
{
    Math m(e);
    const Value a = m.in("in1", Kind::Vector3);
    const Value b = m.in("in2", Kind::Vector3);
    return m.finish(a.valid && b.valid ? m.vmath("cross_product", "cross", Kind::Vector3, a, b) : Value());
}

bool
expandRotate2d(MtlxExpansion& e)
{
    Math m(e);
    const Value v = m.in("in", Kind::Vector2);
    const Value amount = m.in("amount", Kind::Float);
    Value c[4];
    if (!v.valid || !amount.valid || !mtlxCyclesComponents(e, "split", v, c)) {
        return m.finish(Value());
    }
    const Value radians = m.fmath("radians", "radians", amount);
    const Value sa = m.fmath("sine", "sin", radians);
    const Value ca = m.fmath("cosine", "cos", radians);
    // MaterialX rotates by amount with the matrix [ca sa; -sa ca] applied to a column.
    Value out[4];
    out[0] = m.fmath("add", "x", m.fmath("multiply", "ca_x", ca, c[0]), m.fmath("multiply", "sa_y", sa, c[1]));
    out[1] = m.fmath("subtract", "y", m.fmath("multiply", "ca_y", ca, c[1]), m.fmath("multiply", "sa_x", sa, c[0]));
    return m.finish(mtlxCyclesCombine(e, "rotated", Kind::Vector2, out));
}

// MaterialX's rotation about an axis is the opposite sense of Cycles', so the angle is negated.
bool
expandRotate3d(MtlxExpansion& e)
{
    Math m(e);
    const Value v = m.in("in", Kind::Vector3);
    const Value amount = m.in("amount", Kind::Float);
    const Value axis = m.in("axis", Kind::Vector3);
    if (!v.valid || !amount.valid || !axis.valid) {
        return m.finish(Value());
    }
    MtlxNode node = mtlxCyclesNode("vector_rotate");
    mtlxCyclesSetEnum(node, "rotate_type", "axis");
    mtlxCyclesSet(node, "vector", v);
    mtlxCyclesSet(node, "axis", axis);
    mtlxCyclesSet(node, "angle", m.fmath("multiply", "angle", amount, constant(-kRadiansPerDegree)));
    return m.finish(mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(e, "rotate", std::move(node), "vector")));
}

bool
spaceName(const std::string& space,
          std::string* native)
{
    if (space == "model" || space == "object") {
        *native = "object";
    } else if (space == "world") {
        *native = "world";
    } else {
        return false;
    }
    return true;
}

// An unnamed space on either side, or the same one on both, leaves the value alone.
bool
expandTransformSpace(MtlxExpansion& e,
                     const char* type)
{
    Math m(e);
    const Value v = m.in("in", Kind::Vector3);
    if (!v.valid) {
        return m.finish(Value());
    }
    const std::string from = m.text("fromspace");
    const std::string to = m.text("tospace");
    if (from.empty() || to.empty() || from == to) {
        return m.finish(v);
    }
    std::string nativeFrom;
    std::string nativeTo;
    if (!spaceName(from, &nativeFrom) || !spaceName(to, &nativeTo)) {
        return e.fail("unknown space '" + from + "' or '" + to + "'");
    }
    if (nativeFrom == nativeTo) {
        return m.finish(v);
    }
    MtlxNode node = mtlxCyclesNode("vector_transform");
    mtlxCyclesSetEnum(node, "transform_type", type);
    mtlxCyclesSetEnum(node, "convert_from", nativeFrom);
    mtlxCyclesSetEnum(node, "convert_to", nativeTo);
    mtlxCyclesSet(node, "vector", v);
    return m.finish(mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(e, "transform", std::move(node), "vector")));
}

// A matrix is a constant on the node itself or on the constant matrix node it is connected to.
bool
readMatrix(const MtlxExpansion& e,
           const char* input,
           int dim,
           double out[4][4])
{
    const MtlxNode& source = e.source();
    const MtlxNode* holder = &source;
    const auto connection = source.connections.find(input);
    if (connection != source.connections.end()) {
        holder = e.nativeNode(connection->second.node);
        if (!holder || !holder->foldedOnly) {
            return false;
        }
    }
    const char* const name = connection != source.connections.end() ? "value" : input;
    const auto found = holder->parameters.find(name);
    if (found == holder->parameters.end()) {
        return false;
    }
    const VtValue& value = found->second.value;
    if (dim == 3 && value.IsHolding<GfMatrix3d>()) {
        const GfMatrix3d& mat = value.UncheckedGet<GfMatrix3d>();
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                out[i][j] = mat[i][j];
            }
        }
        return true;
    }
    if (dim == 4 && value.IsHolding<GfMatrix4d>()) {
        const GfMatrix4d& mat = value.UncheckedGet<GfMatrix4d>();
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                out[i][j] = mat[i][j];
            }
        }
        return true;
    }
    return false;
}

// MaterialX multiplies a row vector by the matrix, with the last row as the translation applied to
// a vector extended by 1. The product is a sum of the matrix rows scaled by the input components,
// so each non-zero row becomes one vector scale.
bool
expandTransformMatrix(MtlxExpansion& e,
                      int width,
                      int dim,
                      bool translates)
{
    Math m(e);
    const Kind kind = width == 2 ? Kind::Vector2 : Kind::Vector3;
    double mat[4][4];
    if (!readMatrix(e, "mat", dim, mat)) {
        return e.fail("the matrix is connected or not a constant; a matrix has no native form");
    }
    const Value v = m.in("in", width == 4 ? Kind::Vector4 : kind);
    Value c[4];
    if (!v.valid || !mtlxCyclesComponents(e, "split", v, c)) {
        return m.finish(Value());
    }
    const int rows = width + (translates ? 1 : 0);
    Value sum;
    for (int i = 0; i < rows; ++i) {
        float row[3];
        bool zero = true;
        for (int j = 0; j < 3; ++j) {
            row[j] = j < width ? static_cast<float>(mat[i][j]) : 0.f;
            zero = zero && row[j] == 0.f;
        }
        if (zero) {
            continue;
        }
        const bool translation = i == width;
        Value term;
        if (translation) {
            term = mtlxCyclesConstant(kind, row[0], row[1], row[2]);
        } else if (!c[i].connected) {
            const float s = c[i].constant[0];
            term = mtlxCyclesConstant(kind, row[0] * s, row[1] * s, row[2] * s);
        } else {
            term = m.scale(kind, mtlxCyclesConstant(kind, row[0], row[1], row[2]), c[i]);
        }
        if (!sum.valid) {
            sum = term;
        } else if (isConstant(sum) && isConstant(term)) {
            sum = mtlxCyclesConstant(kind, sum.constant[0] + term.constant[0], sum.constant[1] + term.constant[1], sum.constant[2] + term.constant[2]);
        } else {
            sum = m.vmath("add", "sum", kind, sum, term);
        }
    }
    const Value main = sum.valid ? sum : mtlxCyclesConstant(kind, 0.f, 0.f, 0.f);
    if (width < 4) {
        return m.finish(main);
    }
    Value alpha;
    for (int i = 0; i < 4; ++i) {
        const float weight = static_cast<float>(mat[i][3]);
        if (weight == 0.f) {
            continue;
        }
        const Value term = isConstant(c[i]) ? constant(c[i].constant[0] * weight) : m.fmath("multiply", "alpha_term", c[i], constant(weight));
        alpha = !alpha.valid ? term : (isConstant(alpha) && isConstant(term) ? constant(alpha.constant[0] + term.constant[0]) : m.fmath("add", "alpha_sum", alpha, term));
    }
    return m.finish(Math::joinWide(Kind::Vector4, main, alpha.valid ? alpha : constant(0.f)));
}

enum class Cmp {
    Greater,
    GreaterEq,
    Equal
};

bool
holds(Cmp cmp,
      float a,
      float b)
{
    switch (cmp) {
    case Cmp::Greater:
        return a > b;
    case Cmp::GreaterEq:
        return a >= b;
    case Cmp::Equal:
        return a == b;
    }
    return false;
}

// The comparison is 1 or 0 as a float, which then weighs the two choices. A boolean result is that
// comparison itself. Equality is neither strict comparison holding and each operand being equal to
// itself, which no NaN is; Cycles' compare node takes an epsilon, so it cannot stand in.
bool
expandCompare(MtlxExpansion& e,
              Cmp cmp,
              Kind kind,
              bool booleanResult)
{
    Math m(e);
    const Value v1 = m.in("value1", Kind::Float);
    const Value v2 = m.in("value2", Kind::Float);
    Value a;
    Value b;
    if (!booleanResult) {
        a = m.in("in1", kind);
        b = m.in("in2", kind);
    }
    if (!v1.valid || !v2.valid || (!booleanResult && (!a.valid || !b.valid))) {
        return m.finish(Value());
    }
    if (isConstant(v1) && isConstant(v2)) {
        const bool yes = holds(cmp, v1.constant[0], v2.constant[0]);
        return m.finish(booleanResult ? constant(yes ? 1.f : 0.f) : (yes ? a : b));
    }
    Value test;
    bool picksFirstWhenTrue = true;
    switch (cmp) {
    case Cmp::Greater:
        test = m.fmath("greater_than", "test", v1, v2);
        break;
    case Cmp::GreaterEq:
        test = m.fmath("less_than", "test", v1, v2);
        picksFirstWhenTrue = false;
        break;
    case Cmp::Equal:
        test = m.fmath("subtract", "equal", constant(1.f),
                       m.fmath("maximum", "unequal", m.fmath("less_than", "below", v1, v2), m.fmath("greater_than", "above", v1, v2)));
        for (const Value& v : { v1, v2 }) {
            if (!isConstant(v)) {
                test = m.fmath("multiply", "ordered", test, m.fmath("compare", "self", v, v, constant(0.f)));
            }
        }
        break;
    }
    if (booleanResult) {
        return m.finish(picksFirstWhenTrue ? test : m.fmath("subtract", "not", constant(1.f), test));
    }
    return m.finish(m.lanes(kind, [&](Kind k, auto pick) {
        return picksFirstWhenTrue ? m.select(k, pick(b), pick(a), test) : m.select(k, pick(a), pick(b), test);
    }));
}

// A boolean travels as 1 or 0, so and is the product, or the larger and not the complement.
bool
expandLogic(MtlxExpansion& e,
            const std::string& category)
{
    Math m(e);
    if (category == "not") {
        const Value v = m.in("in", Kind::Float);
        if (!v.valid) {
            return m.finish(Value());
        }
        return m.finish(isConstant(v) ? constant(v.constant[0] > 0.5f ? 0.f : 1.f) : m.fmath("subtract", "not", constant(1.f), v));
    }
    const Value a = m.in("in1", Kind::Float);
    const Value b = m.in("in2", Kind::Float);
    if (!a.valid || !b.valid) {
        return m.finish(Value());
    }
    const bool both = category == "and";
    if (isConstant(a) && isConstant(b)) {
        const bool x = a.constant[0] > 0.5f;
        const bool y = b.constant[0] > 0.5f;
        return m.finish(constant((both ? (x && y) : (x || y)) ? 1.f : 0.f));
    }
    return m.finish(m.fmath(both ? "multiply" : "maximum", "logic", a, b));
}

// MaterialX's switch picks in<k> for the smallest k greater than which, or zero past in10. A
// constant which picks directly; otherwise the choices chain from in10 down, dropping a link whose
// choice equals the constant it would fall through to.
bool
expandSwitch(MtlxExpansion& e,
             Kind kind)
{
    Math m(e);
    const Value which = m.in("which", Kind::Float);
    Value inputs[10];
    for (int i = 0; i < 10; ++i) {
        inputs[i] = m.in(("in" + std::to_string(i + 1)).c_str(), kind);
        if (!inputs[i].valid) {
            return m.finish(Value());
        }
    }
    if (!which.valid) {
        return m.finish(Value());
    }
    const Value zero = mtlxCyclesConstant(kind, 0.f, 0.f, 0.f);
    if (isConstant(which)) {
        const float w = which.constant[0];
        const int k = w < 1.f ? 1 : (w >= 10.f ? 11 : static_cast<int>(std::floor(w)) + 1);
        return m.finish(k > 10 ? zero : inputs[k - 1]);
    }
    // The comparisons are shared by every lane, so each is made once, when a lane first needs it.
    Value tests[10];
    const auto test = [&](int k) {
        if (!tests[k - 1].valid) {
            tests[k - 1] = m.fmath("greater_than", "test", constant(static_cast<float>(k)), which);
        }
        return tests[k - 1];
    };
    return m.finish(m.lanes(kind, [&](Kind kk, auto pick) {
        Value chosen = mtlxCyclesConstant(kk, 0.f, 0.f, 0.f);
        for (int k = 10; k >= 1; --k) {
            const Value x = pick(inputs[k - 1]);
            if (isConstant(chosen) && isConstant(x) && sameConstant(chosen, x)) {
                continue;
            }
            chosen = m.select(kk, chosen, x, test(k));
        }
        return chosen;
    }));
}

enum class Cls {
    Float,
    Vec2,
    Vec3,
    Colour3,
    Vec4,
    Colour4,
    Matrix,
    Other
};

Cls
classify(const std::string& type)
{
    if (type == "float" || type == "integer" || type == "boolean") {
        return Cls::Float;
    }
    if (type == "vector2") {
        return Cls::Vec2;
    }
    if (type == "vector3") {
        return Cls::Vec3;
    }
    if (type == "color3") {
        return Cls::Colour3;
    }
    if (type == "vector4") {
        return Cls::Vec4;
    }
    if (type == "color4") {
        return Cls::Colour4;
    }
    if (type == "matrix33" || type == "matrix44") {
        return Cls::Matrix;
    }
    return Cls::Other;
}

bool
narrowKind(Cls cls,
           Kind* kind)
{
    switch (cls) {
    case Cls::Float:
        *kind = Kind::Float;
        return true;
    case Cls::Vec2:
        *kind = Kind::Vector2;
        return true;
    case Cls::Vec3:
        *kind = Kind::Vector3;
        return true;
    case Cls::Colour3:
        *kind = Kind::Colour3;
        return true;
    case Cls::Vec4:
        *kind = Kind::Vector4;
        return true;
    case Cls::Colour4:
        *kind = Kind::Colour4;
        return true;
    default:
        return false;
    }
}

struct Entry {
    std::string name;
    bool direct = false;
    MtlxExpandFn expand;
    std::string reason;
};

struct Signature {
    std::string category;
    Cls out = Cls::Other;
    std::map<std::string, Cls> inputs;
    std::map<std::string, std::string> inputTypes;

    Cls input(const char* name) const
    {
        const auto it = inputs.find(name);
        return it == inputs.end() ? Cls::Other : it->second;
    }

    bool has(const char* name) const
    {
        return inputs.count(name) != 0;
    }
};

MtlxExpandFn
buildExpansion(const Signature& s,
               bool* direct)
{
    Kind kind = Kind::Float;
    const std::string& category = s.category;
    const auto op = operations().find(category);
    if (op != operations().end()) {
        Kind second = Kind::Float;
        if (!narrowKind(s.out, &kind)) {
            return nullptr;
        }
        const Op native = op->second;
        if (category == "atan2") {
            return [native, kind](MtlxExpansion& e) { return expandAtan2(e, native, kind); };
        }
        if (s.has("in2")) {
            if (!narrowKind(s.input("in2"), &second)) {
                return nullptr;
            }
            return [native, kind, second](MtlxExpansion& e) { return expandBinary(e, native, kind, second); };
        }
        return [native, kind](MtlxExpansion& e) { return expandUnary(e, native, kind); };
    }
    if (category == "invert" || category == "clamp") {
        Kind bound = Kind::Float;
        if (!narrowKind(s.out, &kind) || !narrowKind(s.input(category == "invert" ? "amount" : "low"), &bound)) {
            return nullptr;
        }
        if (category == "invert") {
            return [kind, bound](MtlxExpansion& e) { return expandInvert(e, kind, bound); };
        }
        return [kind, bound](MtlxExpansion& e) { return expandClamp(e, kind, bound); };
    }
    if (category == "smoothstep") {
        return s.out == Cls::Float ? MtlxExpandFn(expandSmoothstep) : nullptr;
    }
    if (category == "normalize" && narrowKind(s.out, &kind)) {
        return [kind](MtlxExpansion& e) { return expandNormalize(e, kind); };
    }
    if (category == "magnitude") {
        if (narrowKind(s.input("in"), &kind)) {
            return [kind](MtlxExpansion& e) { return expandMagnitude(e, kind); };
        }
        return nullptr;
    }
    if (category == "dotproduct") {
        if (narrowKind(s.input("in1"), &kind)) {
            return [kind](MtlxExpansion& e) { return expandDot(e, kind); };
        }
        return nullptr;
    }
    if (category == "crossproduct") {
        return expandCross;
    }
    if (category == "rotate2d") {
        return expandRotate2d;
    }
    if (category == "rotate3d") {
        return expandRotate3d;
    }
    if (category == "transformpoint" || category == "transformvector" || category == "transformnormal") {
        const char* type = category == "transformpoint" ? "point" : (category == "transformvector" ? "vector" : "normal");
        return [type](MtlxExpansion& e) { return expandTransformSpace(e, type); };
    }
    if (category == "transformmatrix") {
        const bool small = s.inputTypes.at("mat") == "matrix33";
        const int width = s.input("in") == Cls::Vec2 ? 2 : (s.input("in") == Cls::Vec4 ? 4 : 3);
        const int dim = small ? 3 : 4;
        return [width, dim](MtlxExpansion& e) { return expandTransformMatrix(e, width, dim, width < dim); };
    }
    if (category == "ifgreater" || category == "ifgreatereq" || category == "ifequal") {
        const Cmp cmp = category == "ifgreater" ? Cmp::Greater : (category == "ifgreatereq" ? Cmp::GreaterEq : Cmp::Equal);
        const bool boolean = !s.has("in1");
        if (!boolean && !narrowKind(s.out, &kind)) {
            return nullptr;
        }
        return [cmp, kind, boolean](MtlxExpansion& e) { return expandCompare(e, cmp, kind, boolean); };
    }
    if (category == "and" || category == "or" || category == "not") {
        return [category](MtlxExpansion& e) { return expandLogic(e, category); };
    }
    if (category == "switch" && narrowKind(s.out, &kind)) {
        *direct = true;
        return [kind](MtlxExpansion& e) { return expandSwitch(e, kind); };
    }
    return nullptr;
}

// A matrix has no native socket, so the constant stays on a node that only the transforms reading it
// look at and that does not reach the result.
bool
expandConstantMatrix(MtlxExpansion& e)
{
    const auto found = e.source().parameters.find("value");
    if (found == e.source().parameters.end()) {
        return e.fail("the constant matrix has no value");
    }
    MtlxNode carrier = mtlxCyclesNode("matrix_constant");
    carrier.foldedOnly = true;
    carrier.parameters["value"] = found->second;
    e.setOutput("out", mtlxCyclesEmit(e, "", std::move(carrier), "out"));
    return true;
}

std::vector<Entry>
enumerate()
{
    std::vector<Entry> entries;
    for (const MaterialX::NodeDefPtr& nodeDef : MtlxLibrary::standard().document()->getNodeDefs()) {
        const std::string category = nodeDef->getNodeString();
        const std::string type = nodeDef->getType();
        if (!families().count(category) || !nodeDef->getNamespace().empty() || type == "BSDF" || type == "EDF" || type == "VDF") {
            continue;
        }
        if (category != "switch" && MtlxLibrary::graphImplementation(nodeDef)) {
            continue;
        }
        Signature s;
        s.category = category;
        s.out = classify(nodeDef->getType());
        bool anyMatrix = s.out == Cls::Matrix;
        for (const MaterialX::InputPtr& input : nodeDef->getActiveInputs()) {
            s.inputs[input->getName()] = classify(input->getType());
            s.inputTypes[input->getName()] = input->getType();
            anyMatrix = anyMatrix || s.inputs[input->getName()] == Cls::Matrix;
        }
        Entry entry;
        entry.name = nodeDef->getQualifiedName(nodeDef->getName());
        const bool matrixOnly = category == "determinant" || category == "invertmatrix" || category == "transpose" || category == "creatematrix";
        const bool constantMatrix = category == "transformmatrix" && s.has("mat") && s.has("in");
        if (matrixOnly || (anyMatrix && !constantMatrix)) {
            entry.reason = kMatrixReason;
        } else {
            entry.expand = buildExpansion(s, &entry.direct);
            if (!entry.expand) {
                entry.reason = "no native form for this variant";
            }
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}
} // anon namespace

void
mapMtlxCyclesMath(MtlxBackend& backend)
{
    for (const char* name : { "ND_constant_matrix33", "ND_constant_matrix44" }) {
        MtlxNodeMapping constantMatrix;
        constantMatrix.expand = expandConstantMatrix;
        backend.map(name, std::move(constantMatrix));
    }
    for (Entry& entry : enumerate()) {
        if (!entry.expand || backend.mapping(entry.name)) {
            continue;
        }
        MtlxNodeMapping mapping;
        mapping.direct = entry.direct;
        mapping.expand = std::move(entry.expand);
        backend.map(entry.name, std::move(mapping));
    }
}

std::vector<MtlxCyclesMathUnsupported>
mtlxCyclesMathUnsupported()
{
    std::vector<MtlxCyclesMathUnsupported> list;
    for (const Entry& entry : enumerate()) {
        if (!entry.expand) {
            list.push_back(MtlxCyclesMathUnsupported { entry.name, entry.reason });
        }
    }
    return list;
}

NATRON_NAMESPACE_EXIT
