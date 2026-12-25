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

#include "PointInstanceEdit.h"

#include <algorithm>
#include <cmath>
#include <type_traits>
#include <unordered_set>

#include <pxr/base/gf/matrix2d.h>
#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/traits.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4i.h>
#include <pxr/base/vt/value.h>

#include "Engine/ContentHasher.h"

NATRON_NAMESPACE_ENTER

namespace PointInstanceEdit {
namespace {
    template <class... Ts>
    struct TypeList { };

    using NumericTypes = TypeList<bool, unsigned char, int, unsigned int, std::int64_t, std::uint64_t,
                                  PXR_NS::GfHalf, float, double,
                                  PXR_NS::GfVec2h, PXR_NS::GfVec2f, PXR_NS::GfVec2d, PXR_NS::GfVec2i,
                                  PXR_NS::GfVec3h, PXR_NS::GfVec3f, PXR_NS::GfVec3d, PXR_NS::GfVec3i,
                                  PXR_NS::GfVec4h, PXR_NS::GfVec4f, PXR_NS::GfVec4d, PXR_NS::GfVec4i,
                                  PXR_NS::GfQuath, PXR_NS::GfQuatf, PXR_NS::GfQuatd,
                                  PXR_NS::GfMatrix2d, PXR_NS::GfMatrix3d, PXR_NS::GfMatrix4d>;
    using TextTypes = TypeList<std::string, PXR_NS::TfToken, PXR_NS::SdfAssetPath>;

    template <class F, class... Ts>
    bool
    dispatchArrayIn(const PXR_NS::VtValue& value,
                    F& f,
                    TypeList<Ts...>)
    {
        return ((value.IsHolding<PXR_NS::VtArray<Ts>>() ? (f(std::type_identity<Ts> {}), true) : false) || ...);
    }

    template <class F, class... Ts>
    bool
    dispatchScalarIn(const PXR_NS::VtValue& value,
                     F& f,
                     TypeList<Ts...>)
    {
        return ((value.IsHolding<Ts>() ? (f(std::type_identity<Ts> {}), true) : false) || ...);
    }

    // Calls f(std::type_identity<T>) for the element type T of the VtArray value holds; false when it
    // holds no array of a type edited here.
    template <class F>
    bool
    dispatchNumeric(const PXR_NS::VtValue& value,
                    F&& f)
    {
        return dispatchArrayIn(value, f, NumericTypes());
    }

    template <class F>
    bool
    dispatchText(const PXR_NS::VtValue& value,
                 F&& f)
    {
        return dispatchArrayIn(value, f, TextTypes());
    }

    template <class F>
    bool
    dispatchAny(const PXR_NS::VtValue& value,
                F&& f)
    {
        return dispatchArrayIn(value, f, NumericTypes()) || dispatchArrayIn(value, f, TextTypes());
    }

    double
    toDouble(PXR_NS::GfHalf v)
    {
        return static_cast<double>(static_cast<float>(v));
    }

    template <class S>
    double
    toDouble(S v)
    {
        return static_cast<double>(v);
    }

    template <class S>
    S
    fromDouble(double v)
    {
        if constexpr (std::is_same_v<S, bool>) {
            return v != 0.;
        } else if constexpr (std::is_same_v<S, PXR_NS::GfHalf>) {
            return PXR_NS::GfHalf(static_cast<float>(v));
        } else if constexpr (std::is_integral_v<S>) {
            return static_cast<S>(std::llround(v));
        } else {
            return static_cast<S>(v);
        }
    }

    template <class T>
    constexpr int
    componentCount()
    {
        if constexpr (PXR_NS::GfIsGfVec<T>::value) {
            return static_cast<int>(T::dimension);
        } else if constexpr (PXR_NS::GfIsGfQuat<T>::value) {
            return 4;
        } else if constexpr (PXR_NS::GfIsGfMatrix<T>::value) {
            return static_cast<int>(T::numRows * T::numColumns);
        } else {
            return 1;
        }
    }

    template <class T>
    void
    getElement(const T& v,
               double* out)
    {
        if constexpr (PXR_NS::GfIsGfVec<T>::value) {
            for (std::size_t k = 0; k < T::dimension; ++k) {
                out[k] = toDouble(v[k]);
            }
        } else if constexpr (PXR_NS::GfIsGfQuat<T>::value) {
            const typename T::ImaginaryType imaginary = v.GetImaginary();
            out[0] = toDouble(imaginary[0]);
            out[1] = toDouble(imaginary[1]);
            out[2] = toDouble(imaginary[2]);
            out[3] = toDouble(v.GetReal());
        } else if constexpr (PXR_NS::GfIsGfMatrix<T>::value) {
            for (std::size_t r = 0; r < T::numRows; ++r) {
                for (std::size_t c = 0; c < T::numColumns; ++c) {
                    out[r * T::numColumns + c] = v[r][c];
                }
            }
        } else {
            out[0] = toDouble(v);
        }
    }

    template <class T>
    T
    makeElement(const double* in)
    {
        if constexpr (PXR_NS::GfIsGfVec<T>::value) {
            T v;
            for (std::size_t k = 0; k < T::dimension; ++k) {
                v[k] = fromDouble<typename T::ScalarType>(in[k]);
            }
            return v;
        } else if constexpr (PXR_NS::GfIsGfQuat<T>::value) {
            using S = typename T::ScalarType;
            return T(fromDouble<S>(in[3]), typename T::ImaginaryType(fromDouble<S>(in[0]), fromDouble<S>(in[1]), fromDouble<S>(in[2])));
        } else if constexpr (PXR_NS::GfIsGfMatrix<T>::value) {
            T v(1);
            for (std::size_t r = 0; r < T::numRows; ++r) {
                for (std::size_t c = 0; c < T::numColumns; ++c) {
                    v[r][c] = in[r * T::numColumns + c];
                }
            }
            return v;
        } else {
            return fromDouble<T>(in[0]);
        }
    }

    template <class T>
    T
    zeroElement()
    {
        if constexpr (PXR_NS::GfIsGfVec<T>::value) {
            return T(fromDouble<typename T::ScalarType>(0.));
        } else if constexpr (PXR_NS::GfIsGfQuat<T>::value) {
            return T::GetIdentity();
        } else if constexpr (PXR_NS::GfIsGfMatrix<T>::value) {
            return T(1);
        } else if constexpr (std::is_same_v<T, std::string> || std::is_same_v<T, PXR_NS::TfToken> || std::is_same_v<T, PXR_NS::SdfAssetPath>) {
            return T();
        } else {
            return fromDouble<T>(0.);
        }
    }

    bool
    isNamed(const InstanceArray& array,
            const PXR_NS::TfToken& name)
    {
        return array.name == name;
    }

    const std::vector<PXR_NS::TfToken>&
    builtInNames()
    {
        static const std::vector<PXR_NS::TfToken> names = {
            PXR_NS::UsdGeomTokens->protoIndices,
            PXR_NS::UsdGeomTokens->ids,
            PXR_NS::UsdGeomTokens->positions,
            PXR_NS::UsdGeomTokens->orientations,
            PXR_NS::UsdGeomTokens->orientationsf,
            PXR_NS::UsdGeomTokens->scales,
            PXR_NS::UsdGeomTokens->velocities,
            PXR_NS::UsdGeomTokens->accelerations,
            PXR_NS::UsdGeomTokens->angularVelocities,
        };

        return names;
    }

    bool
    isNotPerInstance(const std::string& name)
    {
        static const std::string indicesSuffix = ":indices";
        return (name == PXR_NS::UsdGeomTokens->extent.GetString()) || (name == PXR_NS::UsdGeomTokens->invisibleIds.GetString())
            || (name == PXR_NS::UsdGeomTokens->xformOpOrder.GetString()) || (name.rfind("xformOp:", 0) == 0)
            || ((name.size() > indicesSuffix.size()) && (name.compare(name.size() - indicesSuffix.size(), indicesSuffix.size(), indicesSuffix) == 0));
    }

    std::size_t
    arraySize(const PXR_NS::VtValue& value)
    {
        return value.IsArrayValued() ? value.GetArraySize() : 0;
    }

    // Indices of instances, each slot of each: instance * elementSize + e.
    template <class F>
    void
    forEachSlot(std::span<const std::size_t> instances,
                int elementSize,
                F&& f)
    {
        std::size_t n = 0;
        for (std::size_t instance : instances) {
            for (int e = 0; e < elementSize; ++e, ++n) {
                f(instance * static_cast<std::size_t>(elementSize) + static_cast<std::size_t>(e), n);
            }
        }
    }

    std::vector<double>
    getComponentsAt(const InstanceArray& array,
                    std::span<const std::size_t> instances)
    {
        std::vector<double> out;
        dispatchNumeric(array.values, [&](auto tag) {
            using T = typename decltype(tag)::type;
            constexpr int n = componentCount<T>();
            const PXR_NS::VtArray<T>& values = array.values.UncheckedGet<PXR_NS::VtArray<T>>();
            out.resize(instances.size() * static_cast<std::size_t>(array.elementSize) * n);
            forEachSlot(instances, array.elementSize, [&](std::size_t slot, std::size_t k) {
                getElement(values[slot], out.data() + k * n);
            });
        });

        return out;
    }

    constexpr double kIdentityTolerance = 1e-7;

    bool
    isIdentityQuat(const PXR_NS::GfQuatd& q)
    {
        return (std::abs(std::abs(q.GetReal()) - 1.) < kIdentityTolerance) && (q.GetImaginary().GetLength() < kIdentityTolerance);
    }

    bool
    isUnitScale(const PXR_NS::GfVec3d& s)
    {
        return (std::abs(s[0] - 1.) < kIdentityTolerance) && (std::abs(s[1] - 1.) < kIdentityTolerance) && (std::abs(s[2] - 1.) < kIdentityTolerance);
    }

    PXR_NS::GfMatrix3d
    linearPart(const PXR_NS::GfMatrix4d& m)
    {
        return PXR_NS::GfMatrix3d(m[0][0], m[0][1], m[0][2], m[1][0], m[1][1], m[1][2], m[2][0], m[2][1], m[2][2]);
    }

    // The rotation nearest m, found from its rows after taking out their lengths and any mirroring.
    PXR_NS::GfQuatd
    nearestRotation(const PXR_NS::GfMatrix3d& m,
                    PXR_NS::GfVec3d* rowLengths)
    {
        PXR_NS::GfMatrix3d rows = m;
        PXR_NS::GfVec3d lengths;
        for (int r = 0; r < 3; ++r) {
            PXR_NS::GfVec3d row = rows.GetRow(r);
            lengths[r] = row.GetLength();
            if (lengths[r] > 1e-12) {
                rows.SetRow(r, row / lengths[r]);
            }
        }
        if (rows.GetDeterminant() < 0.) {
            lengths[0] = -lengths[0];
            rows.SetRow(0, -rows.GetRow(0));
        }
        if (rowLengths) {
            *rowLengths = lengths;
        }
        if (!rows.Orthonormalize(false)) {
            return PXR_NS::GfQuatd::GetIdentity();
        }

        return PXR_NS::GfMatrix4d(rows, PXR_NS::GfVec3d(0.)).ExtractRotationQuat();
    }

    InstanceArray*
    rotationArray(InstanceArrays* arrays)
    {
        InstanceArray* rotations = arrays->find(PXR_NS::UsdGeomTokens->orientationsf);
        if (!rotations) {
            rotations = arrays->find(PXR_NS::UsdGeomTokens->orientations);
        }

        return rotations;
    }

    const InstanceArray*
    rotationArray(const InstanceArrays& arrays)
    {
        return rotationArray(const_cast<InstanceArrays*>(&arrays));
    }

    // The values of instances from an optional array, or fallback (n per instance) when it is missing.
    std::vector<double>
    readOr(const InstanceArray* array,
           std::span<const std::size_t> instances,
           std::initializer_list<double> fallback)
    {
        if (array) {
            std::vector<double> values = getComponentsAt(*array, instances);
            if (values.size() == instances.size() * fallback.size()) {
                return values;
            }
        }
        std::vector<double> values;
        values.reserve(instances.size() * fallback.size());
        for (std::size_t i = 0; i < instances.size(); ++i) {
            values.insert(values.end(), fallback.begin(), fallback.end());
        }

        return values;
    }

    InstanceArray*
    addBuiltIn(InstanceArrays* arrays,
               const PXR_NS::TfToken& name,
               const PXR_NS::SdfValueTypeName& typeName)
    {
        std::string ignored;
        return findOrAdd(arrays, name, typeName, &ignored);
    }

    void
    appendValue(const PXR_NS::VtValue& value,
                ContentHasher* hasher)
    {
        hasher->appendString(value.GetTypeName());
        const bool handled = dispatchNumeric(value, [&](auto tag) {
            using T = typename decltype(tag)::type;
            const PXR_NS::VtArray<T>& values = value.UncheckedGet<PXR_NS::VtArray<T>>();
            hasher->appendU64(values.size());
            if constexpr (std::is_same_v<T, bool>) {
                for (bool b : values) {
                    hasher->appendBool(b);
                }
            } else {
                hasher->appendBytes(values.cdata(), values.size() * sizeof(T));
            }
        });
        if (handled) {
            return;
        }
        dispatchText(value, [&](auto tag) {
            using T = typename decltype(tag)::type;
            const PXR_NS::VtArray<T>& values = value.UncheckedGet<PXR_NS::VtArray<T>>();
            hasher->appendU64(values.size());
            for (const T& v : values) {
                if constexpr (std::is_same_v<T, PXR_NS::SdfAssetPath>) {
                    hasher->appendString(v.GetAssetPath());
                } else if constexpr (std::is_same_v<T, PXR_NS::TfToken>) {
                    hasher->appendString(v.GetString());
                } else {
                    hasher->appendString(v);
                }
            }
        });
    }

    // Drops each sample equal to both its neighbours, or to the one before it when it is the last:
    // values between kept samples interpolate exactly as before, and an unchanging run is one sample.
    template <class V>
    void
    dropRepeats(std::vector<std::pair<double, V>>* samples)
    {
        if (samples->size() < 2) {
            return;
        }
        std::vector<std::pair<double, V>> kept;
        kept.reserve(samples->size());
        const std::size_t n = samples->size();
        for (std::size_t i = 0; i < n; ++i) {
            const bool sameAsPrevious = (i > 0) && ((*samples)[i].second == (*samples)[i - 1].second);
            const bool sameAsNext = (i + 1 == n) || ((*samples)[i].second == (*samples)[i + 1].second);
            if (!(sameAsPrevious && sameAsNext)) {
                kept.push_back((*samples)[i]);
            }
        }
        samples->swap(kept);
    }

    // Adds a sample, dropping the last one when it equals both the one before it and value, as
    // dropRepeats() would: an unchanging run then holds two samples, however many frames it spans.
    template <class V>
    void
    appendSample(std::vector<std::pair<double, V>>* samples,
                 double time,
                 const V& value)
    {
        const std::size_t n = samples->size();
        if ((n >= 2) && ((*samples)[n - 1].second == value) && ((*samples)[n - 2].second == (*samples)[n - 1].second)) {
            samples->back() = std::make_pair(time, value);

            return;
        }
        samples->emplace_back(time, value);
    }
} // anon namespace

InstanceArray*
InstanceArrays::find(const PXR_NS::TfToken& name)
{
    for (InstanceArray& array : arrays) {
        if (isNamed(array, name)) {
            return &array;
        }
    }

    return nullptr;
}

const InstanceArray*
InstanceArrays::find(const PXR_NS::TfToken& name) const
{
    return const_cast<InstanceArrays*>(this)->find(name);
}

bool
InstanceArrays::hasIds() const
{
    const InstanceArray* ids = find(PXR_NS::UsdGeomTokens->ids);
    return ids && ids->values.IsHolding<PXR_NS::VtInt64Array>();
}

std::vector<std::int64_t>
InstanceArrays::getKeys() const
{
    std::vector<std::int64_t> keys(count);
    if (hasIds()) {
        const PXR_NS::VtInt64Array& ids = find(PXR_NS::UsdGeomTokens->ids)->values.UncheckedGet<PXR_NS::VtInt64Array>();
        std::copy(ids.cbegin(), ids.cend(), keys.begin());
    } else {
        for (std::size_t i = 0; i < count; ++i) {
            keys[i] = static_cast<std::int64_t>(i);
        }
    }

    return keys;
}

bool
InstanceArrays::isModified() const
{
    if (invisibleIdsModified) {
        return true;
    }
    for (const InstanceArray& array : arrays) {
        if (array.modified) {
            return true;
        }
    }

    return false;
}

KeyIndex::KeyIndex(const InstanceArrays& arrays)
    : _byIndex(!arrays.hasIds())
    , _count(arrays.count)
{
    if (_byIndex) {
        return;
    }
    const PXR_NS::VtInt64Array& ids = arrays.find(PXR_NS::UsdGeomTokens->ids)->values.UncheckedGet<PXR_NS::VtInt64Array>();
    _indices.reserve(ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        _indices.emplace(ids[i], i);
    }
}

std::size_t
KeyIndex::find(std::int64_t key) const
{
    if (_byIndex) {
        return ((key >= 0) && (static_cast<std::size_t>(key) < _count)) ? static_cast<std::size_t>(key) : npos;
    }
    const auto found = _indices.find(key);

    return (found == _indices.end()) ? npos : found->second;
}

void
read(const PXR_NS::UsdPrim& instancer,
     PXR_NS::UsdTimeCode time,
     InstanceArrays* arrays,
     std::vector<std::string>* warnings)
{
    *arrays = InstanceArrays();
    const PXR_NS::UsdGeomPointInstancer pointInstancer(instancer);
    PXR_NS::VtIntArray protoIndices;
    pointInstancer.GetProtoIndicesAttr().Get(&protoIndices, time);
    arrays->count = protoIndices.size();
    const std::string where = instancer.GetPath().GetString();

    for (const PXR_NS::TfToken& name : builtInNames()) {
        const PXR_NS::UsdAttribute attribute = instancer.GetAttribute(name);
        PXR_NS::VtValue value;
        if (!attribute || !attribute.HasAuthoredValue() || !attribute.Get(&value, time)) {
            continue;
        }
        if (arraySize(value) != arrays->count) {
            if (warnings) {
                warnings->push_back(where + ": " + name.GetString() + " has " + std::to_string(arraySize(value)) + " elements for "
                                    + std::to_string(arrays->count) + " instances, so it is left as it is.");
            }
            continue;
        }
        InstanceArray array;
        array.name = name;
        array.typeName = attribute.GetTypeName();
        array.values = std::move(value);
        arrays->arrays.push_back(std::move(array));
    }

    for (const PXR_NS::UsdAttribute& attribute : instancer.GetAuthoredAttributes()) {
        const PXR_NS::TfToken& name = attribute.GetName();
        if (isNotPerInstance(name.GetString())
            || (std::find(builtInNames().begin(), builtInNames().end(), name) != builtInNames().end())) {
            continue;
        }
        if (PXR_NS::UsdGeomPrimvar::IsPrimvar(attribute)) {
            const PXR_NS::UsdGeomPrimvar primvar(attribute);
            const PXR_NS::TfToken interpolation = primvar.GetInterpolation();
            if ((interpolation != PXR_NS::UsdGeomTokens->vertex) && (interpolation != PXR_NS::UsdGeomTokens->varying)) {
                continue;
            }
            InstanceArray array;
            array.name = name;
            array.typeName = attribute.GetTypeName();
            array.primvar = true;
            array.interpolation = interpolation;
            array.elementSize = std::max(1, primvar.GetElementSize());
            array.indexed = primvar.IsIndexed();
            const bool got = array.indexed ? primvar.ComputeFlattened(&array.values, time) : attribute.Get(&array.values, time);
            if (!got || !array.typeName.IsArray()) {
                continue;
            }
            if (arraySize(array.values) != arrays->count * static_cast<std::size_t>(array.elementSize)) {
                if (warnings) {
                    warnings->push_back(where + ": " + name.GetString() + " has " + std::to_string(arraySize(array.values)) + " elements for "
                                        + std::to_string(arrays->count) + " instances, so it is left as it is.");
                }
                continue;
            }
            arrays->arrays.push_back(std::move(array));
            continue;
        }
        if (!attribute.GetTypeName().IsArray()) {
            continue;
        }
        InstanceArray array;
        if (!attribute.Get(&array.values, time) || (arraySize(array.values) != arrays->count)) {
            continue;
        }
        array.name = name;
        array.typeName = attribute.GetTypeName();
        arrays->arrays.push_back(std::move(array));
    }

    pointInstancer.GetInvisibleIdsAttr().Get(&arrays->invisibleIds, time);
}

std::vector<double>
getAuthoredTimes(const PXR_NS::UsdPrim& instancer,
                 const PXR_NS::GfInterval& interval)
{
    std::vector<double> times;
    for (const PXR_NS::UsdAttribute& attribute : instancer.GetAuthoredAttributes()) {
        const std::string& name = attribute.GetName().GetString();
        if ((name == PXR_NS::UsdGeomTokens->extent.GetString()) || (name == PXR_NS::UsdGeomTokens->xformOpOrder.GetString())
            || (name.rfind("xformOp:", 0) == 0) || !attribute.ValueMightBeTimeVarying()) {
            continue;
        }
        std::vector<double> samples;
        attribute.GetTimeSamplesInInterval(interval, &samples);
        times.insert(times.end(), samples.begin(), samples.end());
    }
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end()), times.end());

    return times;
}

int
getComponentCount(const PXR_NS::SdfValueTypeName& typeName)
{
    int n = 0;
    auto f = [&](auto tag) {
        using T = typename decltype(tag)::type;
        n = componentCount<T>();
    };
    dispatchScalarIn(typeName.GetScalarType().GetDefaultValue(), f, NumericTypes());

    return n;
}

bool
isTextType(const PXR_NS::SdfValueTypeName& typeName)
{
    bool text = false;
    auto f = [&](auto) {
        text = true;
    };
    dispatchScalarIn(typeName.GetScalarType().GetDefaultValue(), f, TextTypes());

    return text;
}

InstanceArray*
findOrAdd(InstanceArrays* arrays,
          const PXR_NS::TfToken& name,
          const PXR_NS::SdfValueTypeName& typeName,
          std::string* errorMessage)
{
    const PXR_NS::SdfValueTypeName arrayType = typeName.GetArrayType();
    if (!arrayType) {
        *errorMessage = name.GetString() + ": " + typeName.GetAsToken().GetString() + " cannot be stored one per instance.";
        return nullptr;
    }
    if (InstanceArray* existing = arrays->find(name)) {
        if (existing->typeName.GetType() != arrayType.GetType()) {
            *errorMessage = name.GetString() + " is " + existing->typeName.GetAsToken().GetString() + ", not "
                + arrayType.GetAsToken().GetString() + ".";
            return nullptr;
        }
        return existing;
    }
    InstanceArray array;
    array.name = name;
    array.typeName = arrayType;
    array.created = true;
    array.modified = true;
    array.primvar = name.GetString().rfind("primvars:", 0) == 0;
    if (array.primvar) {
        array.interpolation = PXR_NS::UsdGeomTokens->vertex;
    }
    const bool known = dispatchAny(arrayType.GetDefaultValue(), [&](auto tag) {
        using T = typename decltype(tag)::type;
        array.values = PXR_NS::VtValue(PXR_NS::VtArray<T>(arrays->count, zeroElement<T>()));
    });
    if (!known) {
        *errorMessage = name.GetString() + ": " + arrayType.GetAsToken().GetString() + " is not a type that can be edited.";
        return nullptr;
    }
    // Instances the instancer gave no scale have unit scale, which a zero fill would collapse.
    if ((name == PXR_NS::UsdGeomTokens->scales) && array.values.IsHolding<PXR_NS::VtVec3fArray>()) {
        array.values = PXR_NS::VtValue(PXR_NS::VtVec3fArray(arrays->count, PXR_NS::GfVec3f(1.f)));
    }
    arrays->arrays.push_back(std::move(array));

    return &arrays->arrays.back();
}

std::vector<double>
getComponents(const InstanceArray& array)
{
    std::vector<double> out;
    dispatchNumeric(array.values, [&](auto tag) {
        using T = typename decltype(tag)::type;
        constexpr int n = componentCount<T>();
        const PXR_NS::VtArray<T>& values = array.values.UncheckedGet<PXR_NS::VtArray<T>>();
        out.resize(values.size() * n);
        for (std::size_t i = 0; i < values.size(); ++i) {
            getElement(values[i], out.data() + i * n);
        }
    });

    return out;
}

std::vector<double>
getComponents(const InstanceArray& array,
              std::size_t instance)
{
    std::vector<double> out;
    dispatchNumeric(array.values, [&](auto tag) {
        using T = typename decltype(tag)::type;
        constexpr int n = componentCount<T>();
        const PXR_NS::VtArray<T>& values = array.values.UncheckedGet<PXR_NS::VtArray<T>>();
        const std::size_t perInstance = (std::size_t)std::max(array.elementSize, 1);
        const std::size_t first = instance * perInstance;
        if (first + perInstance > values.size()) {
            return;
        }
        out.resize(perInstance * n);
        for (std::size_t k = 0; k < perInstance; ++k) {
            getElement(values[first + k], out.data() + k * n);
        }
    });

    return out;
}

bool
setComponents(InstanceArray* array,
              std::span<const std::size_t> instances,
              std::span<const double> values,
              bool broadcast)
{
    bool changed = false;
    const bool numeric = dispatchNumeric(array->values, [&](auto tag) {
        using T = typename decltype(tag)::type;
        constexpr std::size_t n = componentCount<T>();
        const std::size_t slots = instances.size() * static_cast<std::size_t>(array->elementSize);
        if (broadcast ? (values.size() < n) : (values.size() < slots * n)) {
            return;
        }
        PXR_NS::VtArray<T> data;
        array->values.UncheckedSwap(data);
        const std::size_t size = data.size();
        // Reading through the const view first keeps an array shared with the input from being
        // copied unless an element really changes.
        const PXR_NS::VtArray<T>& view = data;
        T* writable = nullptr;
        forEachSlot(instances, array->elementSize, [&](std::size_t slot, std::size_t k) {
            if (slot >= size) {
                return;
            }
            const T v = makeElement<T>(values.data() + (broadcast ? 0 : k * n));
            if (view[slot] == v) {
                return;
            }
            if (!writable) {
                writable = data.data();
            }
            writable[slot] = v;
            changed = true;
        });
        array->values.UncheckedSwap(data);
    });
    if (changed) {
        array->modified = true;
    }

    return numeric;
}

bool
setText(InstanceArray* array,
        std::span<const std::size_t> instances,
        const std::string& text)
{
    bool changed = false;
    const bool isText = dispatchText(array->values, [&](auto tag) {
        using T = typename decltype(tag)::type;
        T v;
        if constexpr (std::is_same_v<T, PXR_NS::TfToken>) {
            v = PXR_NS::TfToken(text);
        } else if constexpr (std::is_same_v<T, PXR_NS::SdfAssetPath>) {
            v = PXR_NS::SdfAssetPath(text);
        } else {
            v = text;
        }
        PXR_NS::VtArray<T> data;
        array->values.UncheckedSwap(data);
        const std::size_t size = data.size();
        const PXR_NS::VtArray<T>& view = data;
        T* writable = nullptr;
        forEachSlot(instances, array->elementSize, [&](std::size_t slot, std::size_t) {
            if ((slot >= size) || (view[slot] == v)) {
                return;
            }
            if (!writable) {
                writable = data.data();
            }
            writable[slot] = v;
            changed = true;
        });
        array->values.UncheckedSwap(data);
    });
    if (changed) {
        array->modified = true;
    }

    return isText;
}

PXR_NS::GfMatrix4d
getTransform(const InstanceArrays& arrays,
             std::size_t index)
{
    const std::size_t one[1] = { index };
    const std::vector<double> p = readOr(arrays.find(PXR_NS::UsdGeomTokens->positions), one, { 0., 0., 0. });
    const std::vector<double> q = readOr(rotationArray(arrays), one, { 0., 0., 0., 1. });
    const std::vector<double> s = readOr(arrays.find(PXR_NS::UsdGeomTokens->scales), one, { 1., 1., 1. });
    PXR_NS::GfMatrix3d linear;
    linear.SetRotate(PXR_NS::GfQuatd(q[3], q[0], q[1], q[2]).GetNormalized());
    for (int r = 0; r < 3; ++r) {
        linear.SetRow(r, linear.GetRow(r) * s[r]);
    }

    return PXR_NS::GfMatrix4d(linear, PXR_NS::GfVec3d(p[0], p[1], p[2]));
}

void
transformInstances(InstanceArrays* arrays,
                   std::span<const std::size_t> instances,
                   const PXR_NS::GfMatrix4d& delta)
{
    const std::vector<PXR_NS::GfMatrix4d> deltas(instances.size(), delta);
    transformInstances(arrays, instances, deltas);
}

void
transformInstances(InstanceArrays* arrays,
                   std::span<const std::size_t> instances,
                   std::span<const PXR_NS::GfMatrix4d> deltas)
{
    if (instances.empty() || (deltas.size() != instances.size())) {
        return;
    }
    const std::size_t n = instances.size();
    std::vector<double> p = readOr(arrays->find(PXR_NS::UsdGeomTokens->positions), instances, { 0., 0., 0. });
    std::vector<double> q = readOr(rotationArray(arrays), instances, { 0., 0., 0., 1. });
    std::vector<double> s = readOr(arrays->find(PXR_NS::UsdGeomTokens->scales), instances, { 1., 1., 1. });
    const PXR_NS::TfToken derivatives[2] = { PXR_NS::UsdGeomTokens->velocities, PXR_NS::UsdGeomTokens->accelerations };
    std::vector<double> d[2];
    for (int k = 0; k < 2; ++k) {
        if (const InstanceArray* array = arrays->find(derivatives[k])) {
            d[k] = getComponentsAt(*array, instances);
        }
    }
    const InstanceArray* angularArray = arrays->find(PXR_NS::UsdGeomTokens->angularVelocities);
    std::vector<double> w = angularArray ? getComponentsAt(*angularArray, instances) : std::vector<double>();

    bool anyRotation = false;
    bool anyScale = false;
    for (std::size_t i = 0; i < n; ++i) {
        const PXR_NS::GfMatrix4d& delta = deltas[i];
        const PXR_NS::GfMatrix3d deltaLinear = linearPart(delta);
        const PXR_NS::GfVec3d moved = delta.Transform(PXR_NS::GfVec3d(p[i * 3], p[i * 3 + 1], p[i * 3 + 2]));
        p[i * 3] = moved[0];
        p[i * 3 + 1] = moved[1];
        p[i * 3 + 2] = moved[2];

        const PXR_NS::GfQuatd before(q[i * 4 + 3], q[i * 4], q[i * 4 + 1], q[i * 4 + 2]);
        PXR_NS::GfMatrix3d linear;
        linear.SetRotate(before.GetNormalized());
        for (int r = 0; r < 3; ++r) {
            linear.SetRow(r, linear.GetRow(r) * s[i * 3 + r]);
        }
        PXR_NS::GfVec3d scale;
        PXR_NS::GfQuatd after = nearestRotation(linear * deltaLinear, &scale);
        // The sign nearest the old quaternion keeps interpolation between samples on the short arc.
        if (PXR_NS::GfDot(after, before) < 0.) {
            after = -after;
        }
        q[i * 4] = after.GetImaginary()[0];
        q[i * 4 + 1] = after.GetImaginary()[1];
        q[i * 4 + 2] = after.GetImaginary()[2];
        q[i * 4 + 3] = after.GetReal();
        s[i * 3] = scale[0];
        s[i * 3 + 1] = scale[1];
        s[i * 3 + 2] = scale[2];
        anyRotation = anyRotation || !isIdentityQuat(after);
        anyScale = anyScale || !isUnitScale(scale);

        for (int k = 0; k < 2; ++k) {
            if (d[k].size() == n * 3) {
                const PXR_NS::GfVec3d v = PXR_NS::GfVec3d(d[k][i * 3], d[k][i * 3 + 1], d[k][i * 3 + 2]) * deltaLinear;
                d[k][i * 3] = v[0];
                d[k][i * 3 + 1] = v[1];
                d[k][i * 3 + 2] = v[2];
            }
        }
        if (w.size() == n * 3) {
            PXR_NS::GfMatrix3d turn;
            turn.SetRotate(nearestRotation(deltaLinear, nullptr));
            const PXR_NS::GfVec3d v = PXR_NS::GfVec3d(w[i * 3], w[i * 3 + 1], w[i * 3 + 2]) * turn;
            w[i * 3] = v[0];
            w[i * 3 + 1] = v[1];
            w[i * 3 + 2] = v[2];
        }
    }

    InstanceArray* positions = arrays->find(PXR_NS::UsdGeomTokens->positions);
    if (!positions) {
        positions = addBuiltIn(arrays, PXR_NS::UsdGeomTokens->positions, PXR_NS::SdfValueTypeNames->Point3fArray);
    }
    if (positions) {
        setComponents(positions, instances, p, false);
    }
    InstanceArray* rotations = rotationArray(arrays);
    if (!rotations && anyRotation) {
        rotations = addBuiltIn(arrays, PXR_NS::UsdGeomTokens->orientationsf, PXR_NS::SdfValueTypeNames->QuatfArray);
    }
    if (rotations) {
        setComponents(rotations, instances, q, false);
    }
    InstanceArray* scales = arrays->find(PXR_NS::UsdGeomTokens->scales);
    if (!scales && anyScale) {
        scales = addBuiltIn(arrays, PXR_NS::UsdGeomTokens->scales, PXR_NS::SdfValueTypeNames->Float3Array);
    }
    if (scales) {
        setComponents(scales, instances, s, false);
    }
    for (int k = 0; k < 2; ++k) {
        if (d[k].size() == n * 3) {
            setComponents(arrays->find(derivatives[k]), instances, d[k], false);
        }
    }
    if (w.size() == n * 3) {
        setComponents(arrays->find(PXR_NS::UsdGeomTokens->angularVelocities), instances, w, false);
    }
}

void
setTransforms(InstanceArrays* arrays,
              std::span<const std::size_t> instances,
              std::span<const InstanceTransform> transforms)
{
    if (instances.empty() || (transforms.size() != instances.size())) {
        return;
    }
    std::vector<std::size_t> which[3];
    std::vector<double> values[3];
    for (std::size_t i = 0; i < instances.size(); ++i) {
        const InstanceTransform& t = transforms[i];
        if (t.position) {
            which[0].push_back(instances[i]);
            values[0].insert(values[0].end(), { (*t.position)[0], (*t.position)[1], (*t.position)[2] });
        }
        if (t.orientation) {
            const PXR_NS::GfQuatd q = t.orientation->GetNormalized();
            which[1].push_back(instances[i]);
            values[1].insert(values[1].end(), { q.GetImaginary()[0], q.GetImaginary()[1], q.GetImaginary()[2], q.GetReal() });
        }
        if (t.scale) {
            which[2].push_back(instances[i]);
            values[2].insert(values[2].end(), { (*t.scale)[0], (*t.scale)[1], (*t.scale)[2] });
        }
    }
    if (!which[0].empty()) {
        InstanceArray* positions = arrays->find(PXR_NS::UsdGeomTokens->positions);
        if (!positions) {
            positions = addBuiltIn(arrays, PXR_NS::UsdGeomTokens->positions, PXR_NS::SdfValueTypeNames->Point3fArray);
        }
        if (positions) {
            setComponents(positions, which[0], values[0], false);
        }
    }
    if (!which[1].empty()) {
        InstanceArray* rotations = rotationArray(arrays);
        if (!rotations) {
            rotations = addBuiltIn(arrays, PXR_NS::UsdGeomTokens->orientationsf, PXR_NS::SdfValueTypeNames->QuatfArray);
        }
        if (rotations) {
            setComponents(rotations, which[1], values[1], false);
        }
    }
    if (!which[2].empty()) {
        InstanceArray* scales = arrays->find(PXR_NS::UsdGeomTokens->scales);
        if (!scales) {
            scales = addBuiltIn(arrays, PXR_NS::UsdGeomTokens->scales, PXR_NS::SdfValueTypeNames->Float3Array);
        }
        if (scales) {
            setComponents(scales, which[2], values[2], false);
        }
    }
}

void
setHidden(InstanceArrays* arrays,
          std::span<const std::size_t> instances,
          bool hidden)
{
    if (instances.empty()) {
        return;
    }
    const std::vector<std::int64_t> keys = arrays->getKeys();
    std::unordered_set<std::int64_t> chosen;
    chosen.reserve(instances.size());
    for (std::size_t index : instances) {
        if (index < keys.size()) {
            chosen.insert(keys[index]);
        }
    }
    const PXR_NS::VtInt64Array& current = arrays->invisibleIds;
    if (hidden) {
        for (std::int64_t id : current) {
            chosen.erase(id);
        }
        if (chosen.empty()) {
            return;
        }
        std::vector<std::int64_t> added(chosen.begin(), chosen.end());
        std::sort(added.begin(), added.end());
        PXR_NS::VtInt64Array next(current.cbegin(), current.cend());
        next.reserve(next.size() + added.size());
        for (std::int64_t id : added) {
            next.push_back(id);
        }
        arrays->invisibleIds.swap(next);
        arrays->invisibleIdsModified = true;
        return;
    }
    PXR_NS::VtInt64Array next;
    next.reserve(current.size());
    for (std::int64_t id : current) {
        if (chosen.count(id) == 0) {
            next.push_back(id);
        }
    }
    if (next.size() != current.size()) {
        arrays->invisibleIds.swap(next);
        arrays->invisibleIdsModified = true;
    }
}

void
erase(InstanceArrays* arrays,
      const std::vector<char>& erased)
{
    if ((erased.size() != arrays->count) || std::all_of(erased.begin(), erased.end(), [](char e) { return e == 0; })) {
        return;
    }
    const bool byIds = arrays->hasIds();
    std::unordered_set<std::int64_t> erasedIds;
    if (byIds) {
        const std::vector<std::int64_t> keys = arrays->getKeys();
        for (std::size_t i = 0; i < erased.size(); ++i) {
            if (erased[i]) {
                erasedIds.insert(keys[i]);
            }
        }
    }
    std::size_t kept = 0;
    for (char e : erased) {
        kept += e ? 0 : 1;
    }

    for (InstanceArray& array : arrays->arrays) {
        const std::size_t es = static_cast<std::size_t>(array.elementSize);
        dispatchAny(array.values, [&](auto tag) {
            using T = typename decltype(tag)::type;
            const PXR_NS::VtArray<T>& source = array.values.UncheckedGet<PXR_NS::VtArray<T>>();
            PXR_NS::VtArray<T> compacted;
            compacted.reserve(kept * es);
            for (std::size_t i = 0; i < erased.size(); ++i) {
                if (erased[i]) {
                    continue;
                }
                for (std::size_t e = 0; e < es; ++e) {
                    compacted.push_back(source[i * es + e]);
                }
            }
            array.values = PXR_NS::VtValue::Take(compacted);
        });
        array.modified = true;
    }

    PXR_NS::VtInt64Array invisible;
    invisible.reserve(arrays->invisibleIds.size());
    if (byIds) {
        for (std::int64_t id : arrays->invisibleIds) {
            if (erasedIds.count(id) == 0) {
                invisible.push_back(id);
            }
        }
    } else {
        // An index key names whichever instance sits there, so a hidden index moves down by the
        // number of instances removed before it.
        std::vector<std::int64_t> shift(erased.size());
        std::int64_t removed = 0;
        for (std::size_t i = 0; i < erased.size(); ++i) {
            shift[i] = removed;
            removed += erased[i] ? 1 : 0;
        }
        for (std::int64_t index : arrays->invisibleIds) {
            if ((index < 0) || (static_cast<std::size_t>(index) >= erased.size())) {
                invisible.push_back(index - removed);
            } else if (!erased[static_cast<std::size_t>(index)]) {
                invisible.push_back(index - shift[static_cast<std::size_t>(index)]);
            }
        }
    }
    if (invisible != arrays->invisibleIds) {
        arrays->invisibleIds.swap(invisible);
        arrays->invisibleIdsModified = true;
    }
    arrays->count = kept;
}

std::size_t
duplicate(InstanceArrays* arrays,
          std::span<const std::size_t> sources)
{
    const std::size_t first = arrays->count;
    std::vector<std::size_t> valid;
    valid.reserve(sources.size());
    for (std::size_t source : sources) {
        if (source < arrays->count) {
            valid.push_back(source);
        }
    }
    if (valid.empty()) {
        return first;
    }
    const bool byIds = arrays->hasIds();
    std::int64_t nextId = 0;
    if (byIds) {
        for (std::int64_t id : arrays->getKeys()) {
            nextId = std::max(nextId, id + 1);
        }
        for (std::int64_t id : arrays->invisibleIds) {
            nextId = std::max(nextId, id + 1);
        }
    }

    for (InstanceArray& array : arrays->arrays) {
        const std::size_t es = static_cast<std::size_t>(array.elementSize);
        dispatchAny(array.values, [&](auto tag) {
            using T = typename decltype(tag)::type;
            PXR_NS::VtArray<T> data;
            array.values.UncheckedSwap(data);
            data.reserve(data.size() + valid.size() * es);
            for (std::size_t source : valid) {
                for (std::size_t e = 0; e < es; ++e) {
                    const T copy = data[source * es + e];
                    data.push_back(copy);
                }
            }
            array.values.UncheckedSwap(data);
        });
        if (array.name == PXR_NS::UsdGeomTokens->ids) {
            if (array.values.IsHolding<PXR_NS::VtInt64Array>()) {
                PXR_NS::VtInt64Array ids;
                array.values.UncheckedSwap(ids);
                for (std::size_t k = 0; k < valid.size(); ++k) {
                    ids[first + k] = nextId + static_cast<std::int64_t>(k);
                }
                array.values.UncheckedSwap(ids);
            }
        }
        array.modified = true;
    }
    arrays->count += valid.size();

    return first;
}

void
EditCollector::add(double time,
                   const InstanceArrays& arrays)
{
    for (const InstanceArray& array : arrays.arrays) {
        auto found = _byName.find(array.name);
        if (found == _byName.end()) {
            Entry entry;
            entry.attribute.name = array.name;
            entry.attribute.typeName = array.typeName;
            entry.attribute.primvar = array.primvar;
            entry.attribute.interpolation = array.interpolation;
            entry.attribute.elementSize = array.elementSize;
            entry.attribute.created = array.created;
            entry.attribute.blocksIndices = array.indexed;
            found = _byName.emplace(array.name, _entries.size()).first;
            _entries.push_back(std::move(entry));
        }
        Entry& entry = _entries[found->second];
        appendSample(&entry.attribute.samples, time, array.values);
        if (array.modified) {
            entry.modified = true;
            if ((array.name == PXR_NS::UsdGeomTokens->positions) || (array.name == PXR_NS::UsdGeomTokens->orientations)
                || (array.name == PXR_NS::UsdGeomTokens->orientationsf) || (array.name == PXR_NS::UsdGeomTokens->scales)
                || (array.name == PXR_NS::UsdGeomTokens->protoIndices)) {
                _moved = true;
            }
        }
    }
    appendSample(&_invisibleIds, time, arrays.invisibleIds);
    _invisibleIdsModified = _invisibleIdsModified || arrays.invisibleIdsModified;
}

InstancerEdit
EditCollector::finish(const PXR_NS::SdfPath& instancer,
                      bool hasExtent) const
{
    InstancerEdit edit;
    edit.instancer = instancer;
    for (const Entry& entry : _entries) {
        if (!entry.modified) {
            continue;
        }
        TimedAttribute attribute = entry.attribute;
        dropRepeats(&attribute.samples);
        edit.attributes.push_back(std::move(attribute));
    }
    if (_invisibleIdsModified) {
        edit.authorsInvisibleIds = true;
        edit.invisibleIds = _invisibleIds;
        dropRepeats(&edit.invisibleIds);
    }
    edit.blocksExtent = hasExtent && _moved;

    return edit;
}

U64
computeDigest(const InstancerEdit& edit)
{
    ContentHasher hasher;
    hasher.appendString(edit.instancer.GetString());
    hasher.appendU64(edit.attributes.size());
    for (const TimedAttribute& attribute : edit.attributes) {
        hasher.appendString(attribute.name.GetString());
        hasher.appendString(attribute.typeName.GetAsToken().GetString());
        hasher.appendBool(attribute.primvar);
        hasher.appendString(attribute.interpolation.GetString());
        hasher.appendI64(attribute.elementSize);
        hasher.appendBool(attribute.created);
        hasher.appendBool(attribute.blocksIndices);
        hasher.appendU64(attribute.samples.size());
        for (const std::pair<double, PXR_NS::VtValue>& sample : attribute.samples) {
            hasher.appendDouble(sample.first);
            appendValue(sample.second, &hasher);
        }
    }
    hasher.appendBool(edit.authorsInvisibleIds);
    hasher.appendU64(edit.invisibleIds.size());
    for (const std::pair<double, PXR_NS::VtInt64Array>& sample : edit.invisibleIds) {
        hasher.appendDouble(sample.first);
        hasher.appendBytes(sample.second.cdata(), sample.second.size() * sizeof(std::int64_t));
    }
    hasher.appendBool(edit.blocksExtent);

    return hasher.finalize();
}

bool
author(const PXR_NS::SdfLayerHandle& layer,
       const InstancerEdit& edit,
       std::string* errorMessage)
{
    if (edit.attributes.empty() && !edit.authorsInvisibleIds && !edit.blocksExtent) {
        return true;
    }
    const PXR_NS::SdfPrimSpecHandle prim = PXR_NS::SdfCreatePrimInLayer(layer, edit.instancer);
    if (!prim) {
        *errorMessage = "cannot author " + edit.instancer.GetString() + ".";
        return false;
    }
    auto attributeSpec = [&](const PXR_NS::TfToken& name,
                             const PXR_NS::SdfValueTypeName& typeName,
                             bool custom) -> PXR_NS::SdfAttributeSpecHandle {
        PXR_NS::SdfAttributeSpecHandle spec = layer->GetAttributeAtPath(edit.instancer.AppendProperty(name));
        if (!spec) {
            spec = PXR_NS::SdfAttributeSpec::New(prim, name.GetString(), typeName, PXR_NS::SdfVariabilityVarying, custom);
        }
        if (!spec) {
            *errorMessage = "cannot author " + edit.instancer.AppendProperty(name).GetString() + ".";
        }
        return spec;
    };
    auto writeSamples = [&](const PXR_NS::SdfAttributeSpecHandle& spec,
                            const auto& samples) {
        if (samples.size() == 1) {
            spec->SetDefaultValue(PXR_NS::VtValue(samples.front().second));
            return;
        }
        for (const auto& sample : samples) {
            layer->SetTimeSample(spec->GetPath(), sample.first, PXR_NS::VtValue(sample.second));
        }
    };

    for (const TimedAttribute& attribute : edit.attributes) {
        if (attribute.samples.empty()) {
            continue;
        }
        const bool custom = attribute.created && !attribute.primvar
            && (std::find(builtInNames().begin(), builtInNames().end(), attribute.name) == builtInNames().end());
        const PXR_NS::SdfAttributeSpecHandle spec = attributeSpec(attribute.name, attribute.typeName, custom);
        if (!spec) {
            return false;
        }
        if (attribute.created && attribute.primvar) {
            spec->SetInfo(PXR_NS::UsdGeomTokens->interpolation, PXR_NS::VtValue(attribute.interpolation));
            if (attribute.elementSize > 1) {
                spec->SetInfo(PXR_NS::UsdGeomTokens->elementSize, PXR_NS::VtValue(attribute.elementSize));
            }
        }
        writeSamples(spec, attribute.samples);
        if (attribute.blocksIndices) {
            const PXR_NS::TfToken indicesName(attribute.name.GetString() + ":indices");
            const PXR_NS::SdfAttributeSpecHandle indices = attributeSpec(indicesName, PXR_NS::SdfValueTypeNames->IntArray, false);
            if (!indices) {
                return false;
            }
            indices->SetDefaultValue(PXR_NS::VtValue(PXR_NS::SdfValueBlock()));
        }
    }
    if (edit.authorsInvisibleIds && !edit.invisibleIds.empty()) {
        const PXR_NS::SdfAttributeSpecHandle spec = attributeSpec(PXR_NS::UsdGeomTokens->invisibleIds, PXR_NS::SdfValueTypeNames->Int64Array, false);
        if (!spec) {
            return false;
        }
        writeSamples(spec, edit.invisibleIds);
    }
    if (edit.blocksExtent) {
        const PXR_NS::SdfAttributeSpecHandle spec = attributeSpec(PXR_NS::UsdGeomTokens->extent, PXR_NS::SdfValueTypeNames->Float3Array, false);
        if (!spec) {
            return false;
        }
        spec->SetDefaultValue(PXR_NS::VtValue(PXR_NS::SdfValueBlock()));
    }

    return true;
}
} // namespace PointInstanceEdit

NATRON_NAMESPACE_EXIT
