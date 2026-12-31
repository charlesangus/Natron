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

#ifndef NATRON_TESTS_DCTL_DCTLSHIM_H
#define NATRON_TESTS_DCTL_DCTLSHIM_H

// Lets an unmodified DaVinci Resolve DCTL compile as C++, so the vendored upstream files can run
// as live references. Usage, one program per translation unit:
//
//   #include "DctlShim.h"
//   namespace RefSomething {
//   using namespace dctl;
//   enum { first_entry, second_entry };   // a combo's enumerators, in the DCTL's order
//   #include "upstream/.../Something.dctl"
//   }
//
// The shim lives at global scope rather than inside the program namespace because the standard
// headers it needs cannot be included inside a namespace, and DctlReference's API shares float3.
//
// The translation unit needs -ffp-contract=off and no fast-math so float arithmetic rounds per
// operation, as Resolve's DCTL compilers do.

#include <math.h>

#include <cmath>
#include <vector>

namespace dctl {

struct float2 {
    float x, y;
};

struct float3 {
    float x, y, z;
};

inline float2
make_float2(float x, float y)
{
    return float2 { x, y };
}

inline float3
make_float3(float x, float y, float z)
{
    return float3 { x, y, z };
}

// Scalars bind to float only, so a double literal converts instead of making a call ambiguous.
inline float2
operator-(float2 a)
{
    return float2 { -a.x, -a.y };
}
inline float2
operator+(float2 a, float2 b)
{
    return float2 { a.x + b.x, a.y + b.y };
}
inline float2
operator-(float2 a, float2 b)
{
    return float2 { a.x - b.x, a.y - b.y };
}
inline float2
operator*(float2 a, float2 b)
{
    return float2 { a.x * b.x, a.y * b.y };
}
inline float2
operator/(float2 a, float2 b)
{
    return float2 { a.x / b.x, a.y / b.y };
}
inline float2
operator+(float2 a, float s)
{
    return float2 { a.x + s, a.y + s };
}
inline float2
operator-(float2 a, float s)
{
    return float2 { a.x - s, a.y - s };
}
inline float2
operator*(float2 a, float s)
{
    return float2 { a.x * s, a.y * s };
}
inline float2
operator/(float2 a, float s)
{
    return float2 { a.x / s, a.y / s };
}
inline float2
operator+(float s, float2 a)
{
    return float2 { s + a.x, s + a.y };
}
inline float2
operator-(float s, float2 a)
{
    return float2 { s - a.x, s - a.y };
}
inline float2
operator*(float s, float2 a)
{
    return float2 { s * a.x, s * a.y };
}
inline float2
operator/(float s, float2 a)
{
    return float2 { s / a.x, s / a.y };
}
inline float2&
operator+=(float2& a, float2 b)
{
    return a = a + b;
}
inline float2&
operator-=(float2& a, float2 b)
{
    return a = a - b;
}
inline float2&
operator*=(float2& a, float2 b)
{
    return a = a * b;
}
inline float2&
operator/=(float2& a, float2 b)
{
    return a = a / b;
}
inline float2&
operator+=(float2& a, float s)
{
    return a = a + s;
}
inline float2&
operator-=(float2& a, float s)
{
    return a = a - s;
}
inline float2&
operator*=(float2& a, float s)
{
    return a = a * s;
}
inline float2&
operator/=(float2& a, float s)
{
    return a = a / s;
}

inline float3
operator-(float3 a)
{
    return float3 { -a.x, -a.y, -a.z };
}
inline float3
operator+(float3 a, float3 b)
{
    return float3 { a.x + b.x, a.y + b.y, a.z + b.z };
}
inline float3
operator-(float3 a, float3 b)
{
    return float3 { a.x - b.x, a.y - b.y, a.z - b.z };
}
inline float3
operator*(float3 a, float3 b)
{
    return float3 { a.x * b.x, a.y * b.y, a.z * b.z };
}
inline float3
operator/(float3 a, float3 b)
{
    return float3 { a.x / b.x, a.y / b.y, a.z / b.z };
}
inline float3
operator+(float3 a, float s)
{
    return float3 { a.x + s, a.y + s, a.z + s };
}
inline float3
operator-(float3 a, float s)
{
    return float3 { a.x - s, a.y - s, a.z - s };
}
inline float3
operator*(float3 a, float s)
{
    return float3 { a.x * s, a.y * s, a.z * s };
}
inline float3
operator/(float3 a, float s)
{
    return float3 { a.x / s, a.y / s, a.z / s };
}
inline float3
operator+(float s, float3 a)
{
    return float3 { s + a.x, s + a.y, s + a.z };
}
inline float3
operator-(float s, float3 a)
{
    return float3 { s - a.x, s - a.y, s - a.z };
}
inline float3
operator*(float s, float3 a)
{
    return float3 { s * a.x, s * a.y, s * a.z };
}
inline float3
operator/(float s, float3 a)
{
    return float3 { s / a.x, s / a.y, s / a.z };
}
inline float3&
operator+=(float3& a, float3 b)
{
    return a = a + b;
}
inline float3&
operator-=(float3& a, float3 b)
{
    return a = a - b;
}
inline float3&
operator*=(float3& a, float3 b)
{
    return a = a * b;
}
inline float3&
operator/=(float3& a, float3 b)
{
    return a = a / b;
}
inline float3&
operator+=(float3& a, float s)
{
    return a = a + s;
}
inline float3&
operator-=(float3& a, float s)
{
    return a = a - s;
}
inline float3&
operator*=(float3& a, float s)
{
    return a = a * s;
}
inline float3&
operator/=(float3& a, float s)
{
    return a = a / s;
}

inline float
_powf(float x, float y)
{
    return ::powf(x, y);
}
inline float
_fmaxf(float x, float y)
{
    return ::fmaxf(x, y);
}
inline float
_fminf(float x, float y)
{
    return ::fminf(x, y);
}
inline float
_fabs(float x)
{
    return ::fabsf(x);
}
inline float
_logf(float x)
{
    return ::logf(x);
}
inline float
_expf(float x)
{
    return ::expf(x);
}
inline float
_log2f(float x)
{
    return ::log2f(x);
}
inline float
_sqrtf(float x)
{
    return ::sqrtf(x);
}
inline float
_exp10f(float x)
{
    return ::exp10f(x);
}
inline float
_log10f(float x)
{
    return ::log10f(x);
}
inline float
_fmod(float x, float y)
{
    return ::fmodf(x, y);
}
inline float
_exp2f(float x)
{
    return ::exp2f(x);
}
inline float
_sinf(float x)
{
    return ::sinf(x);
}
inline float
_cosf(float x)
{
    return ::cosf(x);
}
inline float
_atan2f(float y, float x)
{
    return ::atan2f(y, x);
}
inline float
_hypotf(float x, float y)
{
    return ::hypotf(x, y);
}
inline float
_clampf(float x, float lo, float hi)
{
    return ::fminf(::fmaxf(x, lo), hi);
}

// Some upstream files define these helpers themselves, with these exact signatures. As templates,
// the shim's versions lose overload resolution to such a definition (which ADL on float3 would
// otherwise make ambiguous) and still serve files that rely on them without defining them.
template <int = 0>
inline float
_sign(float x)
{
    if (x > 0.0f) {
        return 1.0f;
    }
    if (x < 0.0f) {
        return -1.0f;
    }
    return 0.0f;
}

template <int = 0>
inline float
_radians(float d)
{
    return d * (3.14159265358979323846f / 180.0f);
}

template <int = 0>
inline float
_degrees(float r)
{
    return r * (180.0f / 3.14159265358979323846f);
}

template <int = 0>
inline float
_mixf(float a, float b, float f)
{
    return a * (1.0f - f) + b * f;
}

template <int = 0>
inline float3
_mixf3(float3 a, float3 b, float f)
{
    return make_float3(_mixf(a.x, b.x, f), _mixf(a.y, b.y, f), _mixf(a.z, b.z, f));
}

template <int = 0>
inline float
_smoothstepf(float e0, float e1, float x)
{
    x = _clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

template <int = 0>
inline float3
_smoothstepf3(float e0, float e1, float3 x)
{
    return make_float3(_smoothstepf(e0, e1, x.x), _smoothstepf(e0, e1, x.y), _smoothstepf(e0, e1, x.z));
}

enum class ParamKind {
    SliderFloat,
    CheckBox,
    Combo
};

struct ParamBinding {
    const char* name;
    ParamKind kind;
    void* storage;
    double defaultValue;
};

struct ParamRegistrar {
    ParamRegistrar(std::vector<ParamBinding>& table, const ParamBinding& binding)
    {
        table.push_back(binding);
    }
};

} // namespace dctl

namespace {
// Internal linkage gives each translation unit, and so each wrapped program, its own table.
inline std::vector<dctl::ParamBinding>&
dctlTranslationUnitParams()
{
    static std::vector<dctl::ParamBinding> table;
    return table;
}
} // namespace

#define __DEVICE__ inline
#define __CONSTANT__ const
#define __RESOLVE_VER_MAJOR__ 19
#define __RESOLVE_VER_MINOR__ 1

#define DCTL_SHIM_FIRST_(first, ...) first

// A brace list's commas split it into several macro arguments, so only the default (the first
// argument after the kind) is read; combo enumerators are declared by the wrapper instead.
#define DEFINE_UI_PARAMS(name, label, kind, ...) DCTL_SHIM_PARAM_##kind(name, __VA_ARGS__)
#define DCTL_SHIM_PARAM_DCTLUI_SLIDER_FLOAT(name, ...) \
    DCTL_SHIM_DECLARE_(float, name, ::dctl::ParamKind::SliderFloat, DCTL_SHIM_FIRST_(__VA_ARGS__, ))
#define DCTL_SHIM_PARAM_DCTLUI_CHECK_BOX(name, ...) \
    DCTL_SHIM_DECLARE_(bool, name, ::dctl::ParamKind::CheckBox, DCTL_SHIM_FIRST_(__VA_ARGS__, ))
#define DCTL_SHIM_PARAM_DCTLUI_COMBO_BOX(name, ...) \
    DCTL_SHIM_DECLARE_(int, name, ::dctl::ParamKind::Combo, DCTL_SHIM_FIRST_(__VA_ARGS__, ))
#define DCTL_SHIM_DECLARE_(type, name, kind, value)        \
    type name = value;                                     \
    const ::dctl::ParamRegistrar name##DctlShimRegistrar_( \
        dctlTranslationUnitParams(), ::dctl::ParamBinding { #name, kind, &name, static_cast<double>(value) });

#define DEFINE_UI_TOOLTIP(...)

// Declares a combo's enumerators in the DCTL's order and keeps their spelling, so a test can
// compare them with the vendored file's list.
#define DCTL_COMBO_ENUMERATORS(param, ...)                   \
    enum param##DctlComboEnumerators_ : int { __VA_ARGS__ }; \
    const char* const param##DctlComboSpelling_ = #__VA_ARGS__;

#endif // NATRON_TESTS_DCTL_DCTLSHIM_H
