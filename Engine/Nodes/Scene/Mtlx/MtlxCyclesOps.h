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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxCyclesOps_h
#define Engine_Nodes_Scene_Mtlx_MtlxCyclesOps_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXCYCLESOPS_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#ifdef NATRON_MTLXCYCLESOPS_RESTORE_EMIT
#undef NATRON_MTLXCYCLESOPS_RESTORE_EMIT
#define emit
#endif

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Value-level helpers the Cycles mapping files share: math and vector math nodes over
 * MtlxCyclesValue operands, and lanes() to run an operation on a 4-wide value as a colour or vector
 * part plus a float part. Internal to the MaterialX Cycles backend.
 **/
namespace MtlxCyclesOps {
using Kind = MtlxCyclesKind;
using Value = MtlxCyclesValue;

// A native math operation for one MaterialX category. vector is null when Cycles' vector math lacks
// the operation, which then runs per component. leaksZ marks operations that turn the zero z of a
// vector2 into something else.
struct Op {
    const char* math;
    const char* vector;
    bool leaksZ;
    float second;
};

inline MtlxParameter
vectorParameter(float x, float y, float z)
{
    return MtlxParameter { PXR_NS::VtValue(PXR_NS::GfVec3f(x, y, z)), "vector3", std::string() };
}

inline std::string
stringOf(const PXR_NS::VtValue& value)
{
    if (value.IsHolding<std::string>()) {
        return value.UncheckedGet<std::string>();
    }
    if (value.IsHolding<PXR_NS::TfToken>()) {
        return value.UncheckedGet<PXR_NS::TfToken>().GetString();
    }
    return std::string();
}

inline Value
constant(float v)
{
    return mtlxCyclesConstant(Kind::Float, v);
}

inline bool
isColour(Kind kind)
{
    return kind == Kind::Colour3;
}

inline bool
isWide(Kind kind)
{
    return kind == Kind::Vector4 || kind == Kind::Colour4;
}

// The three-wide kind a 4-wide kind carries its first three components as.
inline Kind
mainKind(Kind kind)
{
    return kind == Kind::Colour4 ? Kind::Colour3 : (kind == Kind::Vector4 ? Kind::Vector3 : kind);
}

inline bool
isConstant(const Value& v)
{
    return v.valid && !v.connected;
}

inline bool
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

    // The dot product of two 4-wide values: the three-wide dot plus the product of the fourths.
    Value wideDot(const Value& a,
                  const Value& b)
    {
        const Value main = vmath("dot_product", "dot", mainKind(a.kind), mainOf(a), mainOf(b), Value(), true);
        return fmath("multiply_add", "dot_alpha", alphaOf(a), alphaOf(b), main);
    }

    Value wideLength(const Value& v)
    {
        return fmath("sqrt", "length", wideDot(v, v));
    }

    // The first three components of a 4-wide value, or v itself for any other kind.
    static Value mainOf(const Value& v)
    {
        if (!v.valid || !isWide(v.kind)) {
            return v;
        }
        Value main = v;
        main.kind = mainKind(v.kind);
        main.alphaConnected = false;
        main.constant[3] = 0.f;
        return main;
    }

    // The fourth component of a 4-wide value as a float, or v itself for any other kind (a float
    // operand of a 4-wide operation applies to every component).
    static Value alphaOf(const Value& v)
    {
        if (!v.valid || !isWide(v.kind)) {
            return v;
        }
        return v.alphaConnected ? mtlxCyclesConnected(Kind::Float, v.alphaConnection) : constant(v.constant[3]);
    }

    static Value joinWide(Kind kind,
                          const Value& main,
                          const Value& alpha)
    {
        if (!main.valid || !alpha.valid) {
            return Value();
        }
        Value v = main;
        v.kind = kind;
        v.alphaConnected = alpha.connected;
        v.alphaConnection = alpha.connection;
        v.constant[3] = alpha.constant[0];
        return v;
    }

    // Runs compute(kind, pick) once for a narrow kind, with pick the identity. For a 4-wide kind it
    // runs on the first three components as a colour or vector and again on the fourth as a float,
    // pick selecting that part of each operand, and joins the two results.
    template <class F>
    Value lanes(Kind kind,
                F compute)
    {
        if (!isWide(kind)) {
            return compute(kind, [](const Value& v) { return v; });
        }
        const Value main = compute(mainKind(kind), [](const Value& v) { return mainOf(v); });
        const Value alpha = compute(Kind::Float, [](const Value& v) { return alphaOf(v); });
        return joinWide(kind, main, alpha);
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
} // namespace MtlxCyclesOps

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxCyclesOps_h
