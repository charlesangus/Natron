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

#include "USDSetAttributeTweak.h"

#include <algorithm>
#include <cstdint>
#include <limits>

NATRON_NAMESPACE_ENTER

namespace USDSetAttributeTweak {
namespace {
    using PXR_NS::GfHalf;
    using PXR_NS::VtArray;
    using PXR_NS::VtValue;

    template <typename T>
    T
    mul(const T& a,
        const T& b)
    {
        return a * b;
    }

#define NATRON_TWEAK_VEC_MUL(V) \
    V mul(const V& a, const V& b) { return PXR_NS::GfCompMult(a, b); }
    NATRON_TWEAK_VEC_MUL(PXR_NS::GfVec2f)
    NATRON_TWEAK_VEC_MUL(PXR_NS::GfVec3f)
    NATRON_TWEAK_VEC_MUL(PXR_NS::GfVec4f)
    NATRON_TWEAK_VEC_MUL(PXR_NS::GfVec2d)
    NATRON_TWEAK_VEC_MUL(PXR_NS::GfVec3d)
    NATRON_TWEAK_VEC_MUL(PXR_NS::GfVec4d)
#undef NATRON_TWEAK_VEC_MUL

    template <typename T>
    T
    apply(Op op,
          const T& a,
          const T& b,
          bool* /*clamped*/)
    {
        return (op == Op::Add) ? T(a + b) : mul(a, b);
    }

    template <>
    GfHalf
    apply<GfHalf>(Op op,
                  const GfHalf& a,
                  const GfHalf& b,
                  bool* /*clamped*/)
    {
        const float fa = (float)a;
        const float fb = (float)b;
        return GfHalf((op == Op::Add) ? (fa + fb) : (fa * fb));
    }

    template <>
    int
    apply<int>(Op op,
               const int& a,
               const int& b,
               bool* /*clamped*/)
    {
        const int64_t r = (op == Op::Add) ? ((int64_t)a + (int64_t)b) : ((int64_t)a * (int64_t)b);
        return (int)std::min<int64_t>(std::max<int64_t>(r, std::numeric_limits<int>::min()), std::numeric_limits<int>::max());
    }

    unsigned int
    applyUint(Op op,
              unsigned int a,
              int64_t b,
              bool* clamped)
    {
        // Both operands fit in 32 bits, so the 64-bit product cannot overflow.
        const int64_t r = (op == Op::Add) ? ((int64_t)a + b) : ((int64_t)a * b);
        if (r < 0) {
            *clamped = true;
            return 0;
        }
        if (r > (int64_t)std::numeric_limits<unsigned int>::max()) {
            *clamped = true;
            return std::numeric_limits<unsigned int>::max();
        }
        return (unsigned int)r;
    }

    const char*
    verb(Op op)
    {
        return (op == Op::Add) ? "added to" : "multiplied";
    }

    bool
    amountAsInt64(const VtValue& value,
                  int64_t* amount)
    {
        if (value.IsHolding<unsigned int>()) {
            *amount = (int64_t)value.UncheckedGet<unsigned int>();
            return true;
        }
        if (value.IsHolding<int>()) {
            *amount = (int64_t)value.UncheckedGet<int>();
            return true;
        }
        return false;
    }

    template <typename T>
    bool
    tryScalar(Op op,
              const VtValue& existing,
              const VtValue& value,
              VtValue* result,
              std::string* error,
              bool* clamped,
              bool* handled)
    {
        if (!existing.IsHolding<T>()) {
            return false;
        }
        *handled = true;
        if (!value.IsHolding<T>()) {
            *error = "a " + value.GetTypeName() + " cannot be " + verb(op) + " a " + existing.GetTypeName();
            return false;
        }
        *result = VtValue(apply<T>(op, existing.UncheckedGet<T>(), value.UncheckedGet<T>(), clamped));
        return true;
    }

    template <typename T>
    bool
    tryArray(Op op,
             const VtValue& existing,
             const VtValue& value,
             VtValue* result,
             std::string* error,
             bool* clamped,
             bool* handled)
    {
        if (!existing.IsHolding<VtArray<T>>()) {
            return false;
        }
        *handled = true;
        if (!value.IsHolding<T>()) {
            *error = "a " + value.GetTypeName() + " cannot be " + verb(op) + " a " + existing.GetTypeName();
            return false;
        }
        VtArray<T> out = existing.UncheckedGet<VtArray<T>>();
        const T amount = value.UncheckedGet<T>();
        for (T& element : out) {
            element = apply<T>(op, element, amount, clamped);
        }
        *result = VtValue(out);
        return true;
    }

    bool
    tryUint(Op op,
            bool array,
            const VtValue& existing,
            const VtValue& value,
            VtValue* result,
            std::string* error,
            bool* clamped,
            bool* handled)
    {
        if (array ? !existing.IsHolding<VtArray<unsigned int>>() : !existing.IsHolding<unsigned int>()) {
            return false;
        }
        *handled = true;
        int64_t amount = 0;
        if (!amountAsInt64(value, &amount)) {
            *error = "a " + value.GetTypeName() + " cannot be " + verb(op) + " a " + existing.GetTypeName();
            return false;
        }
        if (array) {
            VtArray<unsigned int> out = existing.UncheckedGet<VtArray<unsigned int>>();
            for (unsigned int& element : out) {
                element = applyUint(op, element, amount, clamped);
            }
            *result = VtValue(out);
        } else {
            *result = VtValue(applyUint(op, existing.UncheckedGet<unsigned int>(), amount, clamped));
        }
        return true;
    }

    template <typename T>
    bool
    tryType(Op op,
            bool array,
            const VtValue& existing,
            const VtValue& value,
            VtValue* result,
            std::string* error,
            bool* clamped,
            bool* handled)
    {
        return array ? tryArray<T>(op, existing, value, result, error, clamped, handled)
                     : tryScalar<T>(op, existing, value, result, error, clamped, handled);
    }

    bool
    run(Op op,
        bool array,
        const VtValue& existing,
        const VtValue& value,
        VtValue* result,
        std::string* error,
        bool* clamped)
    {
        bool localClamped = false;
        bool* flag = clamped ? clamped : &localClamped;
        *flag = false;
        std::string localError;
        std::string* err = error ? error : &localError;
        VtValue out;
        bool handled = false;
        bool ok = false;

        if (tryUint(op, array, existing, value, &out, err, flag, &handled)) {
            ok = true;
        } else if (!handled) {
#define NATRON_TWEAK_TRY(T)                                                              \
    if (!handled && tryType<T>(op, array, existing, value, &out, err, flag, &handled)) { \
        ok = true;                                                                       \
    }
            NATRON_TWEAK_TRY(int)
            NATRON_TWEAK_TRY(GfHalf)
            NATRON_TWEAK_TRY(float)
            NATRON_TWEAK_TRY(double)
            NATRON_TWEAK_TRY(PXR_NS::GfVec2f)
            NATRON_TWEAK_TRY(PXR_NS::GfVec3f)
            NATRON_TWEAK_TRY(PXR_NS::GfVec4f)
            NATRON_TWEAK_TRY(PXR_NS::GfVec2d)
            NATRON_TWEAK_TRY(PXR_NS::GfVec3d)
            NATRON_TWEAK_TRY(PXR_NS::GfVec4d)
#undef NATRON_TWEAK_TRY
        }

        if (ok) {
            *result = out;
            return true;
        }
        if (!handled) {
            *err = existing.GetTypeName() + " cannot be " + verb(op);
        }
        *flag = false;
        return false;
    }
} // anonymous namespace

bool
combine(Op op,
        const VtValue& existing,
        const VtValue& value,
        VtValue* result,
        std::string* error,
        bool* clamped)
{
    return run(op, false, existing, value, result, error, clamped);
}

bool
combineArray(Op op,
             const VtValue& existingArray,
             const VtValue& value,
             VtValue* result,
             std::string* error,
             bool* clamped)
{
    return run(op, true, existingArray, value, result, error, clamped);
}
} // namespace USDSetAttributeTweak

NATRON_NAMESPACE_EXIT
