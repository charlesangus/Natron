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
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
using Kind = MtlxCyclesKind;
using Value = MtlxCyclesValue;

const float kRadiansPerDegree = 0.017453292519943295f;

// Cycles' logarithm node takes the base as its second operand.
const float kEulerNumber = 2.7182818284590452f;

const char* const kMatrixReason = "matrices have no Cycles socket";
const char* const kWideReason = "a vector4 or color4 result cannot leave a node as one native connection";

// A native math operation for one MaterialX category. vector is null when Cycles' vector math lacks
// the operation, which then runs per component. leaksZ marks operations that turn the zero z of a
// vector2 into something else.
struct Op {
    const char* math;
    const char* vector;
    bool leaksZ;
    float second;
};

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
        "transpose", "creatematrix", "ifgreater", "ifgreatereq", "ifequal", "switch"
    };
    return names;
}

MtlxParameter
vectorParameter(float x, float y, float z)
{
    return MtlxParameter { VtValue(GfVec3f(x, y, z)), "vector3", std::string() };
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

Value
constant(float v)
{
    return mtlxCyclesConstant(Kind::Float, v);
}

bool
isColour(Kind kind)
{
    return kind == Kind::Colour3;
}

bool
isConstant(const Value& v)
{
    return v.valid && !v.connected;
}

bool
sameConstant(const Value& a,
             const Value& b)
{
    const int count = mtlxCyclesComponentCount(a.kind);
    for (int i = 0; i < count; ++i) {
        if (a.constant[i] != b.constant[i]) {
            return false;
        }
    }
    return true;
}

class Math {
public:
    explicit Math(MtlxExpansion& expansion)
        : e(expansion)
    {
    }

    Value in(const char* input,
             Kind kind) const
    {
        return mtlxCyclesInput(e, input, kind);
    }

    std::string text(const char* input) const
    {
        const auto it = e.source().parameters.find(input);
        return it == e.source().parameters.end() ? std::string() : stringOf(it->second.value);
    }

    bool finish(const Value& v)
    {
        if (!v.valid) {
            return e.fail("an input has no value of the expected type");
        }
        return mtlxCyclesOutput(e, "out", v);
    }

    Value fmath(const char* type,
                const char* suffix,
                const Value& a,
                const Value& b = Value(),
                const Value& c = Value())
    {
        MtlxNode node = mtlxCyclesNode("math");
        mtlxCyclesSetEnum(node, "math_type", type);
        mtlxCyclesSet(node, "value1", a);
        mtlxCyclesSet(node, "value2", b);
        mtlxCyclesSet(node, "value3", c);
        return mtlxCyclesConnected(Kind::Float, mtlxCyclesEmit(e, suffix, std::move(node), "value"));
    }

    // A vector math node; valueOutput picks its float output over its vector one.
    Value vmath(const char* type,
                const char* suffix,
                Kind kind,
                const Value& a,
                const Value& b = Value(),
                const Value& c = Value(),
                bool valueOutput = false)
    {
        MtlxNode node = mtlxCyclesNode("vector_math");
        mtlxCyclesSetEnum(node, "math_type", type);
        mtlxCyclesSet(node, "vector1", a);
        mtlxCyclesSet(node, "vector2", b);
        mtlxCyclesSet(node, "vector3", c);
        return mtlxCyclesConnected(valueOutput ? Kind::Float : kind, mtlxCyclesEmit(e, suffix, std::move(node), valueOutput ? "value" : "vector"));
    }

    Value maskZ(const Value& v)
    {
        if (!v.connected) {
            return v;
        }
        MtlxNode node = mtlxCyclesNode("vector_math");
        mtlxCyclesSetEnum(node, "math_type", "multiply");
        mtlxCyclesSet(node, "vector1", v);
        node.parameters["vector2"] = vectorParameter(1.f, 1.f, 0.f);
        return mtlxCyclesConnected(Kind::Vector2, mtlxCyclesEmit(e, "flat", std::move(node), "vector"));
    }

    // A float spread over every component of kind.
    Value broadcast(const Value& f,
                    Kind kind)
    {
        if (!f.valid || kind == Kind::Float) {
            return f;
        }
        const float z = kind == Kind::Vector2 ? 0.f : f.constant[0];
        if (!f.connected) {
            return mtlxCyclesConstant(kind, f.constant[0], f.constant[0], z);
        }
        Value spread = isColour(kind) ? mtlxCyclesFloatToColour(e, "spread", f) : mtlxCyclesFloatToVector(e, "spread", f);
        spread.kind = kind;
        return kind == Kind::Vector2 ? maskZ(spread) : spread;
    }

    // op applied to args of kind. Per component when vector math lacks it.
    Value apply(const Op& op,
                Kind kind,
                std::initializer_list<Value> args,
                const char* suffix)
    {
        const Value* a = args.begin();
        const int count = static_cast<int>(args.size());
        for (int i = 0; i < count; ++i) {
            if (!a[i].valid) {
                return Value();
            }
        }
        if (kind == Kind::Float) {
            return fmathOp(op, suffix, a, count);
        }
        if (op.vector) {
            Value r = vmath(op.vector, suffix, kind, a[0], count > 1 ? a[1] : Value(), count > 2 ? a[2] : Value());
            return kind == Kind::Vector2 && op.leaksZ ? maskZ(r) : r;
        }
        const int width = mtlxCyclesComponentCount(kind);
        Value split[3][4];
        for (int i = 0; i < count; ++i) {
            if (!mtlxCyclesComponents(e, std::string(suffix) + "_split" + std::to_string(i), a[i], split[i])) {
                return Value();
            }
        }
        Value out[4];
        for (int j = 0; j < width; ++j) {
            const Value parts[3] = { split[0][j], count > 1 ? split[1][j] : Value(), count > 2 ? split[2][j] : Value() };
            out[j] = fmathOp(op, (std::string(suffix) + "_" + std::to_string(j)).c_str(), parts, count);
        }
        return mtlxCyclesCombine(e, std::string(suffix) + "_join", kind, out);
    }

    Value fclamp(const Value& v,
                 const Value& low,
                 const Value& high)
    {
        MtlxNode node = mtlxCyclesNode("clamp");
        mtlxCyclesSetEnum(node, "clamp_type", "minmax");
        mtlxCyclesSet(node, "value", v);
        mtlxCyclesSet(node, "min", low);
        mtlxCyclesSet(node, "max", high);
        return mtlxCyclesConnected(Kind::Float, mtlxCyclesEmit(e, "clamped", std::move(node), "result"));
    }

    // a where f is 0 and b where it is 1.
    Value select(Kind kind,
                 const Value& a,
                 const Value& b,
                 const Value& f)
    {
        if (kind == Kind::Float) {
            const Value delta = fmath("subtract", "delta", b, a);
            return fmath("multiply_add", "picked", delta, f, a);
        }
        MtlxNode node = mtlxCyclesNode("mix");
        mtlxCyclesSetEnum(node, "mix_type", "mix");
        mtlxCyclesSet(node, "color1", a);
        mtlxCyclesSet(node, "color2", b);
        mtlxCyclesSet(node, "fac", f);
        return mtlxCyclesConnected(kind, mtlxCyclesEmit(e, "picked", std::move(node), "color"));
    }

    Value scale(Kind kind,
                const Value& v,
                const Value& factor)
    {
        MtlxNode node = mtlxCyclesNode("vector_math");
        mtlxCyclesSetEnum(node, "math_type", "scale");
        mtlxCyclesSet(node, "vector1", v);
        mtlxCyclesSet(node, "scale", factor);
        return mtlxCyclesConnected(kind, mtlxCyclesEmit(e, "scaled", std::move(node), "vector"));
    }

    MtlxExpansion& e;

private:
    Value fmathOp(const Op& op,
                  const char* suffix,
                  const Value* a,
                  int count)
    {
        Value second = count > 1 ? a[1] : Value();
        if (op.second != 0.f) {
            second = constant(op.second);
        }
        return fmath(op.math, suffix, a[0], second, count > 2 ? a[2] : Value());
    }
};

bool
expandBinary(MtlxExpansion& e,
             const Op& op,
             Kind kind,
             Kind second)
{
    Math m(e);
    const Value a = m.in("in1", kind);
    Value b = m.in("in2", second);
    if (!a.valid || !b.valid) {
        return m.finish(Value());
    }
    if (second == Kind::Float && kind != Kind::Float) {
        if (std::string(op.math) == "multiply") {
            return m.finish(m.scale(kind, a, b));
        }
        b = m.broadcast(b, kind);
    }
    return m.finish(m.apply(op, kind, { a, b }, "op"));
}

bool
expandUnary(MtlxExpansion& e,
            const Op& op,
            Kind kind)
{
    Math m(e);
    return m.finish(m.apply(op, kind, { m.in("in", kind) }, "op"));
}

bool
expandAtan2(MtlxExpansion& e,
            const Op& op,
            Kind kind)
{
    Math m(e);
    return m.finish(m.apply(op, kind, { m.in("iny", kind), m.in("inx", kind) }, "op"));
}

bool
expandInvert(MtlxExpansion& e,
             Kind kind,
             Kind amountKind)
{
    Math m(e);
    const Value v = m.in("in", kind);
    Value amount = m.in("amount", amountKind);
    if (!v.valid || !amount.valid) {
        return m.finish(Value());
    }
    if (amountKind == Kind::Float) {
        amount = m.broadcast(amount, kind);
    }
    return m.finish(m.apply(operations().at("subtract"), kind, { amount, v }, "op"));
}

bool
expandClamp(MtlxExpansion& e,
            Kind kind,
            Kind boundKind)
{
    Math m(e);
    const Value v = m.in("in", kind);
    Value low = m.in("low", boundKind);
    Value high = m.in("high", boundKind);
    if (!v.valid || !low.valid || !high.valid) {
        return m.finish(Value());
    }
    if (kind == Kind::Float) {
        return m.finish(m.fclamp(v, low, high));
    }
    if (boundKind == Kind::Float) {
        low = m.broadcast(low, kind);
        high = m.broadcast(high, kind);
    }
    const Value floored = m.apply(operations().at("max"), kind, { v, low }, "low");
    return m.finish(m.apply(operations().at("min"), kind, { floored, high }, "high"));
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
    return m.finish(m.fmath("multiply", "smooth", m.fmath("multiply", "square", t, t), falloff));
}

bool
expandNormalize(MtlxExpansion& e,
                Kind kind)
{
    Math m(e);
    const Value v = m.in("in", kind);
    return m.finish(v.valid ? m.vmath("normalize", "normalized", kind, v) : Value());
}

bool
expandMagnitude(MtlxExpansion& e,
                Kind kind)
{
    Math m(e);
    const Value v = m.in("in", kind);
    return m.finish(v.valid ? m.vmath("length", "length", kind, v, Value(), Value(), true) : Value());
}

bool
expandDot(MtlxExpansion& e,
          Kind kind)
{
    Math m(e);
    const Value a = m.in("in1", kind);
    const Value b = m.in("in2", kind);
    return m.finish(a.valid && b.valid ? m.vmath("dot_product", "dot", kind, a, b, Value(), true) : Value());
}

bool
expandCross(MtlxExpansion& e)
{
    Math m(e);
    const Value a = m.in("in1", Kind::Vector3);
    const Value b = m.in("in2", Kind::Vector3);
    return m.finish(a.valid && b.valid ? m.vmath("cross_product", "cross", Kind::Vector3, a, b) : Value());
}

// A connected vector4 has no single native connection, so only constants reach these.
bool
readWide(const MtlxExpansion& e,
         const char* input,
         float out[4])
{
    const MtlxNode& source = e.source();
    const auto found = source.parameters.find(input);
    if (source.connections.count(input) || found == source.parameters.end() || !found->second.value.IsHolding<GfVec4f>()) {
        return false;
    }
    const GfVec4f& v = found->second.value.UncheckedGet<GfVec4f>();
    std::copy(v.data(), v.data() + 4, out);
    return true;
}

bool
expandWideMagnitude(MtlxExpansion& e)
{
    float v[4];
    if (!readWide(e, "in", v)) {
        return e.fail("a connected vector4 cannot be carried natively");
    }
    return mtlxCyclesOutput(e, "out", constant(std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3])));
}

bool
expandWideDot(MtlxExpansion& e)
{
    float a[4];
    float b[4];
    if (!readWide(e, "in1", a) || !readWide(e, "in2", b)) {
        return e.fail("a connected vector4 cannot be carried natively");
    }
    return mtlxCyclesOutput(e, "out", constant(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]));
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

bool
readMatrix(const MtlxNode& source,
           const char* input,
           int dim,
           double out[4][4])
{
    const auto found = source.parameters.find(input);
    if (source.connections.count(input) || found == source.parameters.end()) {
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
    if (!readMatrix(e.source(), "mat", dim, mat)) {
        return e.fail("the matrix is connected or not a constant; a matrix has no native form");
    }
    const Value v = m.in("in", kind);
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
    return m.finish(sum.valid ? sum : mtlxCyclesConstant(kind, 0.f, 0.f, 0.f));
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
// comparison itself. Cycles' compare treats values within FLT_EPSILON as equal.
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
    switch (cmp) {
    case Cmp::Greater: {
        const Value f = m.fmath("greater_than", "test", v1, v2);
        return m.finish(booleanResult ? f : m.select(kind, b, a, f));
    }
    case Cmp::GreaterEq: {
        const Value less = m.fmath("less_than", "test", v1, v2);
        return m.finish(booleanResult ? m.fmath("subtract", "not", constant(1.f), less) : m.select(kind, a, b, less));
    }
    case Cmp::Equal: {
        const Value f = m.fmath("compare", "test", v1, v2, constant(0.f));
        return m.finish(booleanResult ? f : m.select(kind, b, a, f));
    }
    }
    return false;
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
    Value chosen = zero;
    for (int k = 10; k >= 1; --k) {
        const Value& x = inputs[k - 1];
        if (isConstant(chosen) && isConstant(x) && sameConstant(chosen, x)) {
            continue;
        }
        chosen = m.select(kind, chosen, x, m.fmath("greater_than", "test", constant(static_cast<float>(k)), which));
    }
    return m.finish(chosen);
}

enum class Cls {
    Float,
    Vec2,
    Vec3,
    Colour3,
    Wide,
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
    if (type == "vector4" || type == "color4") {
        return Cls::Wide;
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
        if (s.input("in") == Cls::Wide) {
            return expandWideMagnitude;
        }
        if (narrowKind(s.input("in"), &kind)) {
            return [kind](MtlxExpansion& e) { return expandMagnitude(e, kind); };
        }
        return nullptr;
    }
    if (category == "dotproduct") {
        if (s.input("in1") == Cls::Wide) {
            return expandWideDot;
        }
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
        const int width = s.input("in") == Cls::Vec2 ? 2 : 3;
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
    if (category == "switch" && narrowKind(s.out, &kind)) {
        *direct = true;
        return [kind](MtlxExpansion& e) { return expandSwitch(e, kind); };
    }
    return nullptr;
}

std::vector<Entry>
enumerate()
{
    std::vector<Entry> entries;
    for (const MaterialX::NodeDefPtr& nodeDef : MtlxLibrary::standard().document()->getNodeDefs()) {
        const std::string category = nodeDef->getNodeString();
        if (!families().count(category) || !nodeDef->getNamespace().empty()) {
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
        const bool constantMatrix = category == "transformmatrix" && s.out != Cls::Wide && s.has("mat") && s.has("in");
        if (matrixOnly || (anyMatrix && !constantMatrix && s.out != Cls::Wide)) {
            entry.reason = kMatrixReason;
        } else if (s.out == Cls::Wide) {
            entry.reason = kWideReason;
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
