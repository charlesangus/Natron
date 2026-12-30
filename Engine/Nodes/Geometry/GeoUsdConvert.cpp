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

#include "GeoUsdConvert.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#ifdef emit
#define NATRON_GEOUSDCONVERT_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4i.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/base/vt/typeHeaders.h>
#include <pxr/base/vt/visitValue.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/usd/tokens.h>
#include <pxr/usd/usdGeom/basisCurves.h>
#include <pxr/usd/usdGeom/curves.h>
#include <pxr/usd/usdGeom/pointBased.h>
#include <pxr/usd/usdGeom/points.h>
#include <pxr/usd/usdGeom/primvar.h>
#include <pxr/usd/usdGeom/subset.h>
#include <pxr/usd/usdVol/openVDBAsset.h>
#include <pxr/usd/usdVol/tokens.h>
#include <pxr/usd/usdVol/volume.h>
#ifdef NATRON_GEOUSDCONVERT_RESTORE_EMIT
#undef NATRON_GEOUSDCONVERT_RESTORE_EMIT
#define emit
#endif

#include "Engine/Geo/GeoBezier.h"
#include "Engine/Geo/GeoDict.h"
#include "Engine/Geo/GeoDictJson.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPage.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Hash64.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {

struct Tokens {
    const TfToken mesh { "Mesh" };
    const TfToken basisCurves { "BasisCurves" };
    const TfToken points { "Points" };
    const TfToken pointInstancer { "PointInstancer" };
    const TfToken geomSubset { "GeomSubset" };
    const TfToken xform { "Xform" };
    const TfToken scope { "Scope" };
    const TfToken prototypes { "Prototypes" };
    const TfToken xformOpTransform { "xformOp:transform" };
    const TfToken xformOpTranslate { "xformOp:translate" };
    const TfToken xformOpRotateXYZ { "xformOp:rotateXYZ" };
    const TfToken xformOpScale { "xformOp:scale" };
    const TfToken pathAttr { "path" };
    const TfToken volume { "Volume" };
    const TfToken openVDBAsset { "OpenVDBAsset" };
};

const Tokens&
tokens()
{
    static const Tokens t;

    return t;
}

std::size_t
storageBytes(GeoStorageEnum storage)
{
    switch (storage) {
    case eGeoStorageInt32:
    case eGeoStorageFloat32:
    case eGeoStorageDict:
    case eGeoStorageString:
        return 4;
    case eGeoStorageInt64:
    case eGeoStorageFloat64:
        return 8;
    }

    return 4;
}

template <class Elem>
VtValue
packArray(const void* flat,
          std::size_t count)
{
    VtArray<Elem> a(count);
    if (count) {
        std::memcpy(static_cast<void*>(a.data()), flat, count * sizeof(Elem));
    }

    return VtValue(std::move(a));
}

template <class Elem>
VtValue
packScalar(const void* flat)
{
    Elem e;
    std::memcpy(static_cast<void*>(&e), flat, sizeof(Elem));

    return VtValue(e);
}

// Accepts the array type and, for constant primvars authored as scalars, the element type.
template <class Elem>
bool
unpackArray(const VtValue& value,
            std::vector<std::uint64_t>* flat,
            std::size_t* count)
{
    const Elem* data = nullptr;
    std::size_t n = 0;
    if (value.IsHolding<VtArray<Elem>>()) {
        const VtArray<Elem>& a = value.UncheckedGet<VtArray<Elem>>();
        data = a.cdata();
        n = a.size();
    } else if (value.IsHolding<Elem>()) {
        data = &value.UncheckedGet<Elem>();
        n = 1;
    } else {
        return false;
    }
    flat->assign((n * sizeof(Elem) + 7) / 8, 0);
    if (n) {
        std::memcpy(static_cast<void*>(flat->data()), static_cast<const void*>(data), n * sizeof(Elem));
    }
    *count = n;

    return true;
}

struct GeoUsdType {
    GeoStorageEnum storage;
    int tupleSize;
    GeoTypeInfoEnum typeInfo;
    SdfValueTypeName scalar;
    std::size_t elementBytes;
    VtValue (*pack)(const void*, std::size_t);
    VtValue (*packOne)(const void*);
    bool (*unpack)(const VtValue&, std::vector<std::uint64_t>*, std::size_t*);
    // Export only picks a row whose exportable flag is set; the others are read-only aliases.
    bool exportable;
};

template <class Elem>
GeoUsdType
row(GeoStorageEnum storage,
    int tupleSize,
    GeoTypeInfoEnum typeInfo,
    const SdfValueTypeName& scalar,
    bool exportable = true)
{
    return GeoUsdType { storage, tupleSize, typeInfo, scalar, sizeof(Elem), &packArray<Elem>, &packScalar<Elem>, &unpackArray<Elem>, exportable };
}

const std::vector<GeoUsdType>&
typeTable()
{
    static const std::vector<GeoUsdType> table = [] {
        const auto& n = SdfValueTypeNames;

        return std::vector<GeoUsdType> {
            row<float>(eGeoStorageFloat32, 1, eGeoTypeInfoNone, n->Float),
            row<GfVec2f>(eGeoStorageFloat32, 2, eGeoTypeInfoNone, n->Float2),
            row<GfVec3f>(eGeoStorageFloat32, 3, eGeoTypeInfoNone, n->Float3),
            row<GfVec4f>(eGeoStorageFloat32, 4, eGeoTypeInfoNone, n->Float4),
            row<GfVec3f>(eGeoStorageFloat32, 3, eGeoTypeInfoColour, n->Color3f),
            row<GfVec4f>(eGeoStorageFloat32, 4, eGeoTypeInfoColour, n->Color4f),
            row<GfVec3f>(eGeoStorageFloat32, 3, eGeoTypeInfoNormal, n->Normal3f),
            row<GfVec3f>(eGeoStorageFloat32, 3, eGeoTypeInfoPoint, n->Point3f),
            row<GfVec3f>(eGeoStorageFloat32, 3, eGeoTypeInfoVector, n->Vector3f),
            // GfQuatf stores the imaginary part first, the attribute's (x, y, z, w) order.
            row<GfQuatf>(eGeoStorageFloat32, 4, eGeoTypeInfoQuaternion, n->Quatf),
            row<GfVec2f>(eGeoStorageFloat32, 2, eGeoTypeInfoTextureCoord, n->TexCoord2f),
            row<GfVec3f>(eGeoStorageFloat32, 3, eGeoTypeInfoTextureCoord, n->TexCoord3f),
            row<double>(eGeoStorageFloat64, 1, eGeoTypeInfoNone, n->Double),
            row<GfVec2d>(eGeoStorageFloat64, 2, eGeoTypeInfoNone, n->Double2),
            row<GfVec3d>(eGeoStorageFloat64, 3, eGeoTypeInfoNone, n->Double3),
            row<GfVec4d>(eGeoStorageFloat64, 4, eGeoTypeInfoNone, n->Double4),
            row<GfVec3d>(eGeoStorageFloat64, 3, eGeoTypeInfoColour, n->Color3d),
            row<GfVec4d>(eGeoStorageFloat64, 4, eGeoTypeInfoColour, n->Color4d),
            row<GfVec3d>(eGeoStorageFloat64, 3, eGeoTypeInfoNormal, n->Normal3d),
            row<GfVec3d>(eGeoStorageFloat64, 3, eGeoTypeInfoPoint, n->Point3d),
            row<GfVec3d>(eGeoStorageFloat64, 3, eGeoTypeInfoVector, n->Vector3d),
            row<GfQuatd>(eGeoStorageFloat64, 4, eGeoTypeInfoQuaternion, n->Quatd),
            row<GfMatrix4d>(eGeoStorageFloat64, 16, eGeoTypeInfoMatrix, n->Matrix4d),
            row<GfVec2d>(eGeoStorageFloat64, 2, eGeoTypeInfoTextureCoord, n->TexCoord2d),
            row<int>(eGeoStorageInt32, 1, eGeoTypeInfoNone, n->Int),
            row<GfVec2i>(eGeoStorageInt32, 2, eGeoTypeInfoNone, n->Int2),
            row<GfVec3i>(eGeoStorageInt32, 3, eGeoTypeInfoNone, n->Int3),
            row<GfVec4i>(eGeoStorageInt32, 4, eGeoTypeInfoNone, n->Int4),
            row<std::int64_t>(eGeoStorageInt64, 1, eGeoTypeInfoNone, n->Int64),
        };
    }();

    return table;
}

const GeoUsdType*
findExportType(GeoStorageEnum storage,
               int tupleSize,
               GeoTypeInfoEnum typeInfo)
{
    for (const GeoUsdType& t : typeTable()) {
        if (t.exportable && t.storage == storage && t.tupleSize == tupleSize && t.typeInfo == typeInfo) {
            return &t;
        }
    }
    for (const GeoUsdType& t : typeTable()) {
        if (t.exportable && t.storage == storage && t.tupleSize == tupleSize && t.typeInfo == eGeoTypeInfoNone) {
            return &t;
        }
    }

    return nullptr;
}

const GeoUsdType*
findReadType(const SdfValueTypeName& scalar)
{
    for (const GeoUsdType& t : typeTable()) {
        if (t.scalar == scalar) {
            return &t;
        }
    }

    return nullptr;
}

// USD draws boxes and origins itself; the other displays draw the geometry and leave the rest
// to the primvar.
TfToken
drawModeForViewportLod(const std::string& lod)
{
    if (lod == "box") {
        return UsdGeomTokens->bounds;
    }
    if (lod == "centroid") {
        return UsdGeomTokens->origin;
    }

    return UsdGeomTokens->default_;
}

const GeoAttribute*
viewportLodAttribute(const GeoDetail& d)
{
    const GeoAttribute* a = d.findAttribute(eGeoAttribClassPrimitive, kGeoViewportLodAttr);

    return (a && (a->storage() == eGeoStorageString) && !a->isArray()) ? a : nullptr;
}

bool
isPackedIntrinsic(const std::string& name)
{
    return name == kGeoPackedXformAttr || name == kGeoPackedBoundsAttr || name == kGeoPackedDetailAttr || name == kGeoPackedUSDPathAttr || name == kGeoPackedUSDParentXformAttr || name == kGeoVDBGridAttr || name == kGeoVDBBoundsAttr;
}

bool
isCurveKind(GeoUsdPrimKindEnum kind)
{
    return kind == eGeoUsdPrimCurves || kind == eGeoUsdPrimBezierCurves || kind == eGeoUsdPrimBezierCurvesClosed;
}

// USD holds the wrap of a curves prim once, so open and closed Bezier curves are separate prims.
bool
isBezierKind(GeoUsdPrimKindEnum kind)
{
    return kind == eGeoUsdPrimBezierCurves || kind == eGeoUsdPrimBezierCurvesClosed;
}

std::string
kindName(GeoUsdPrimKindEnum kind)
{
    switch (kind) {
    case eGeoUsdPrimMesh:
        return "mesh";
    case eGeoUsdPrimCurves:
        return "curves";
    case eGeoUsdPrimBezierCurves:
    case eGeoUsdPrimBezierCurvesClosed:
        return "bezier";
    case eGeoUsdPrimPoints:
        return "points";
    case eGeoUsdPrimInstancer:
        return "instancer";
    case eGeoUsdPrimNativeInstances:
        return "instances";
    case eGeoUsdPrimOverride:
        return "override";
    case eGeoUsdPrimXform:
        return "xform";
    case eGeoUsdPrimTyped:
        return "prim";
    case eGeoUsdPrimVolume:
        return "volume";
    }

    return "prim";
}

TfToken
kindTypeName(GeoUsdPrimKindEnum kind)
{
    const Tokens& tk = tokens();
    switch (kind) {
    case eGeoUsdPrimMesh:
        return tk.mesh;
    case eGeoUsdPrimCurves:
    case eGeoUsdPrimBezierCurves:
    case eGeoUsdPrimBezierCurvesClosed:
        return tk.basisCurves;
    case eGeoUsdPrimPoints:
        return tk.points;
    case eGeoUsdPrimInstancer:
        return tk.pointInstancer;
    case eGeoUsdPrimNativeInstances:
    case eGeoUsdPrimXform:
        return tk.xform;
    case eGeoUsdPrimOverride:
    case eGeoUsdPrimTyped:
        break;
    case eGeoUsdPrimVolume:
        return tk.volume;
    }

    return TfToken();
}

// Attributes that author prim metadata and properties instead of primvars.
bool
isPrimStateAttributeName(const std::string& name)
{
    for (const char* special : { kGeoUsdActiveAttr, kGeoUsdVisibilityAttr, kGeoUsdPurposeAttr, kGeoUsdKindAttr, kGeoUsdInheritsAttr, kGeoUsdSpecializesAttr, kGeoUsdPrimTypeAttr, kGeoUsdApiSchemasAttr, kGeoUsdInstancerPathAttr, kGeoUsdPrototypesPathAttr }) {
        if (name == special) {
            return true;
        }
    }

    return false;
}

std::vector<std::string>
splitList(std::string_view text)
{
    std::vector<std::string> items;
    std::string current;
    for (char c : text) {
        if (c == ',' || std::isspace(static_cast<unsigned char>(c))) {
            if (!current.empty()) {
                items.push_back(std::move(current));
                current.clear();
            }
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) {
        items.push_back(std::move(current));
    }

    return items;
}

// The world transform of a point: its position with `transform` (3x3 or 4x4, row-vector layout),
// else `orient` (x, y, z, w), `scale` and `pscale`.
GfMatrix4d
pointTransform(const GeoDetail& d,
               GeoOffset point)
{
    const auto numeric = [&](const char* name, int minimum) -> const GeoAttribute* {
        const GeoAttribute* a = d.findAttribute(eGeoAttribClassPoint, name);

        return (a && geoIsNumeric(*a) && a->tupleSize() >= minimum) ? a : nullptr;
    };
    double buffer[16];
    const auto read = [&](const GeoAttribute* a) {
        geoReadNumeric(*a, std::size_t(point), std::span<double>(buffer, std::min<std::size_t>(std::size_t(a->tupleSize()), 16)));
    };
    const std::array<double, 3> at = d.pointPosition(point);
    GfVec3d position(at[0], at[1], at[2]);
    GfMatrix4d m(1.);
    const GeoAttribute* transform = numeric("transform", 9);
    if (transform && (transform->tupleSize() == 9 || transform->tupleSize() == 16)) {
        read(transform);
        const int n = transform->tupleSize() == 16 ? 4 : 3;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                m[r][c] = buffer[r * n + c];
            }
        }
        if (n == 4) {
            position += GfVec3d(buffer[12], buffer[13], buffer[14]);
        }
    } else {
        GfVec3d scale(1.);
        if (const GeoAttribute* a = numeric("scale", 3)) {
            read(a);
            scale = GfVec3d(buffer[0], buffer[1], buffer[2]);
        }
        if (const GeoAttribute* a = numeric("pscale", 1)) {
            read(a);
            scale *= buffer[0];
        }
        m.SetScale(scale);
        if (const GeoAttribute* a = numeric("orient", 4)) {
            read(a);
            const double length = std::sqrt(buffer[0] * buffer[0] + buffer[1] * buffer[1] + buffer[2] * buffer[2] + buffer[3] * buffer[3]);
            if (length > 0.) {
                GfMatrix4d rotation(1.);
                rotation.SetRotate(GfQuatd(buffer[3] / length, GfVec3d(buffer[0], buffer[1], buffer[2]) / length));
                m = m * rotation;
            }
        }
    }
    m.SetTranslateOnly(position);

    return m;
}

// The local transform that puts a prim under @p parent at @p world, both USD (row-vector)
// matrices; @p world itself when the parent cannot be inverted.
GfMatrix4d
relativeTo(const GfMatrix4d& world,
           const GfMatrix4d& parent)
{
    double det = 0.;
    const GfMatrix4d inverse = parent.GetInverse(&det);
    if (std::abs(det) < 1e-12) {
        return world;
    }

    return world * inverse;
}

bool
isDirection(GeoTypeInfoEnum typeInfo)
{
    return (typeInfo == eGeoTypeInfoNormal) || (typeInfo == eGeoTypeInfoVector);
}

// The row-vector matrix that carries directions of @p typeInfo as @p m carries points: the
// inverse transpose for normals, @p m itself for vectors, of which TransformDir() uses the
// linear part only.
GfMatrix4d
directionMatrix(const GfMatrix4d& m,
                GeoTypeInfoEnum typeInfo)
{
    if (typeInfo != eGeoTypeInfoNormal) {
        return m;
    }
    double det = 0.;
    const GfMatrix4d inverse = m.GetInverse(&det);
    if (std::abs(det) < 1e-12) {
        return m;
    }

    return inverse.GetTranspose();
}

// Carries @p count float or double 3-vectors of @p typeInfo in place by @p directions, from
// directionMatrix(); normals come out unit length.
void
carryDirections(void* data,
                GeoStorageEnum storage,
                std::size_t count,
                const GfMatrix4d& directions,
                GeoTypeInfoEnum typeInfo)
{
    const auto carry = [&](GfVec3d v) {
        v = directions.TransformDir(v);
        const double length = v.GetLength();
        if ((typeInfo == eGeoTypeInfoNormal) && (length > 1e-12)) {
            v /= length;
        }

        return v;
    };
    if (storage == eGeoStorageFloat32) {
        float* f = static_cast<float*>(data);
        for (std::size_t i = 0; i < count; ++i) {
            const GfVec3d v = carry(GfVec3d(f[i * 3], f[i * 3 + 1], f[i * 3 + 2]));
            f[i * 3] = float(v[0]);
            f[i * 3 + 1] = float(v[1]);
            f[i * 3 + 2] = float(v[2]);
        }
    } else if (storage == eGeoStorageFloat64) {
        double* d = static_cast<double*>(data);
        for (std::size_t i = 0; i < count; ++i) {
            const GfVec3d v = carry(GfVec3d(d[i * 3], d[i * 3 + 1], d[i * 3 + 2]));
            d[i * 3] = v[0];
            d[i * 3 + 1] = v[1];
            d[i * 3 + 2] = v[2];
        }
    }
}

// The elements of a float or double 3-vector value or array value, as doubles.
bool
vec3Elements(const VtValue& value,
             std::vector<GfVec3d>* out)
{
    if (value.IsHolding<VtVec3fArray>()) {
        const VtVec3fArray& a = value.UncheckedGet<VtVec3fArray>();
        out->assign(a.begin(), a.end());

        return true;
    }
    if (value.IsHolding<VtVec3dArray>()) {
        const VtVec3dArray& a = value.UncheckedGet<VtVec3dArray>();
        out->assign(a.begin(), a.end());

        return true;
    }
    if (value.IsHolding<GfVec3f>()) {
        out->assign(1, GfVec3d(value.UncheckedGet<GfVec3f>()));

        return true;
    }
    if (value.IsHolding<GfVec3d>()) {
        out->assign(1, value.UncheckedGet<GfVec3d>());

        return true;
    }

    return false;
}

// The length of the @p index th float or double 3-vector of @p data.
double
directionLength(const void* data,
                GeoStorageEnum storage,
                std::size_t index)
{
    if (storage == eGeoStorageFloat32) {
        const float* f = static_cast<const float*>(data) + index * 3;

        return GfVec3d(f[0], f[1], f[2]).GetLength();
    }
    if (storage == eGeoStorageFloat64) {
        const double* d = static_cast<const double*>(data) + index * 3;

        return GfVec3d(d[0], d[1], d[2]).GetLength();
    }

    return 0.;
}

// Whether the upper 3x3 of a USD (row-vector) matrix shears: its rows are not orthogonal.
bool
shears(const GfMatrix4d& m)
{
    const GfVec3d rows[3] = { m.GetRow3(0), m.GetRow3(1), m.GetRow3(2) };
    const double lengths[3] = { rows[0].GetLength(), rows[1].GetLength(), rows[2].GetLength() };
    const int pairs[3][2] = { { 0, 1 }, { 0, 2 }, { 1, 2 } };
    for (const auto& pair : pairs) {
        const double scale = lengths[pair[0]] * lengths[pair[1]];
        if ((scale > 1e-24) && (std::abs(GfDot(rows[pair[0]], rows[pair[1]])) > 1e-6 * scale)) {
            return true;
        }
    }

    return false;
}

// A shear-free USD matrix as a point instancer's scale, orientation and position, whose product
// scale * rotation * translation is the matrix again: a reflection is a negative X scale.
void
decomposeInstance(const GfMatrix4d& m,
                  GfVec3f* scale,
                  GfQuath* orientation,
                  GfVec3f* position)
{
    *position = GfVec3f(m.ExtractTranslation());
    const GfVec3d rows[3] = { m.GetRow3(0), m.GetRow3(1), m.GetRow3(2) };
    double lengths[3] = { rows[0].GetLength(), rows[1].GetLength(), rows[2].GetLength() };
    if (m.GetDeterminant3() < 0.) {
        lengths[0] = -lengths[0];
    }
    *scale = GfVec3f(float(lengths[0]), float(lengths[1]), float(lengths[2]));
    if ((std::abs(lengths[0]) < 1e-12) || (std::abs(lengths[1]) < 1e-12) || (std::abs(lengths[2]) < 1e-12)) {
        *orientation = GfQuath(m.RemoveScaleShear().ExtractRotationQuat());

        return;
    }
    GfMatrix4d rotation(1.);
    for (int i = 0; i < 3; ++i) {
        const GfVec3d row = rows[i] / lengths[i];
        rotation.SetRow(i, GfVec4d(row[0], row[1], row[2], 0.));
    }
    *orientation = GfQuath(rotation.ExtractRotationQuat());
}

// A shear-free USD matrix as XformCommonAPI ops, whose product scale * rotateXYZ * translate is
// the matrix again: a reflection is a negative X scale.
void
decomposeCommon(const GfMatrix4d& m,
                GfVec3d* translate,
                GfVec3f* rotateXYZ,
                GfVec3f* scale)
{
    *translate = m.ExtractTranslation();
    const GfVec3d rows[3] = { m.GetRow3(0), m.GetRow3(1), m.GetRow3(2) };
    double lengths[3] = { rows[0].GetLength(), rows[1].GetLength(), rows[2].GetLength() };
    if (m.GetDeterminant3() < 0.) {
        lengths[0] = -lengths[0];
    }
    *scale = GfVec3f(float(lengths[0]), float(lengths[1]), float(lengths[2]));
    GfMatrix4d rotation(1.);
    if ((std::abs(lengths[0]) < 1e-12) || (std::abs(lengths[1]) < 1e-12) || (std::abs(lengths[2]) < 1e-12)) {
        rotation = m.RemoveScaleShear();
        rotation.SetTranslateOnly(GfVec3d(0.));
    } else {
        for (int i = 0; i < 3; ++i) {
            const GfVec3d row = rows[i] / lengths[i];
            rotation.SetRow(i, GfVec4d(row[0], row[1], row[2], 0.));
        }
    }
    // Decompose() takes the axes last applied first, and rotateXYZ applies X first.
    const GfVec3d angles = rotation.ExtractRotation().Decompose(GfVec3d::ZAxis(), GfVec3d::YAxis(), GfVec3d::XAxis());
    *rotateXYZ = GfVec3f(float(angles[2]), float(angles[1]), float(angles[0]));
}

// Writes the local transform m of the prim at primPath as one matrix op, or as the XformCommonAPI ops.
void
setTransformValues(GeoUsdValueMap& values,
                   const SdfPath& primPath,
                   const GfMatrix4d& m,
                   bool common)
{
    const Tokens& tk = tokens();
    if (!common) {
        values[primPath.AppendProperty(tk.xformOpTransform)] = VtValue(m);

        return;
    }
    GfVec3d translate;
    GfVec3f rotate;
    GfVec3f scale;
    decomposeCommon(m, &translate, &rotate, &scale);
    values[primPath.AppendProperty(tk.xformOpTranslate)] = VtValue(translate);
    values[primPath.AppendProperty(tk.xformOpRotateXYZ)] = VtValue(rotate);
    values[primPath.AppendProperty(tk.xformOpScale)] = VtValue(scale);
}

// The matrix attribute @p name records for the element, the identity without one.
GfMatrix4d
recordedMatrix(const GeoDetail& d,
               GeoAttribClassEnum cls,
               const char* name,
               std::size_t off)
{
    const GeoAttribute* a = d.findAttribute(cls, name);
    if (!a || (a->storage() != eGeoStorageFloat64) || (a->tupleSize() != 16) || a->isArray()) {
        return GfMatrix4d(1.);
    }
    GeoMatrix4 m {};
    a->getTuple<double>(off, std::span<double>(m.data(), m.size()));

    return geoUsdMatrix(m);
}

// The field names recorded on primitives read from a USD volume, when the attribute has that shape.
const GeoAttribute*
recordedFieldAttribute(const GeoDetail& d)
{
    const GeoAttribute* a = d.findAttribute(eGeoAttribClassPrimitive, kGeoUsdFieldAttr);

    return (a && (a->storage() == eGeoStorageString) && (a->tupleSize() == 1) && !a->isArray()) ? a : nullptr;
}

// The name a VDB primitive's grid is stored under in its file and named by its field's fieldName:
// its own, else the field it was read through, else "field".
std::string
volumeStoredName(const GeoDetail& d,
                 const GeoAttribute* recorded,
                 GeoOffset off)
{
    std::string name(geoVDBName(d, off));
    if (name.empty() && recorded) {
        name = std::string(recorded->getString(std::size_t(off)));
    }

    return name.empty() ? std::string("field") : name;
}

std::string
volumeDirectoryOf(const GeoUsdConvertOptions& options)
{
    return options.volumeDirectory.empty() ? geoVDBCacheDirectory() : options.volumeDirectory;
}

// The field a VDB primitive's grid becomes in its volume: the field it was read through, else its
// own name, else "field", made an identifier.
TfToken
volumeFieldToken(const GeoDetail& d,
                 const GeoAttribute* recorded,
                 GeoOffset off)
{
    std::string label = recorded ? std::string(recorded->getString(std::size_t(off))) : std::string();
    if (label.empty()) {
        label = std::string(geoVDBName(d, off));
    }

    return TfToken(TfMakeValidIdentifier(label.empty() ? std::string("field") : label));
}

// Gathers the VDB primitives of one path into volumes in primitive order: a field already in the
// path's current volume starts the next one.
class VolumeSplitter {
public:
    std::size_t place(const SdfPath& path,
                      const TfToken& field)
    {
        Group& g = _groups[path];
        if (!g.fields.insert(field).second) {
            ++g.volume;
            g.fields = { field };
        }

        return g.volume;
    }

private:
    struct Group {
        std::size_t volume = 0;
        std::set<TfToken> fields;
    };
    std::map<SdfPath, Group> _groups;
};

// The path attributes that place VDB primitives: a name attribute names their grids instead.
std::vector<const GeoAttribute*>
volumePathAttributes(std::vector<const GeoAttribute*> attributes)
{
    attributes.erase(std::remove_if(attributes.begin(), attributes.end(), [](const GeoAttribute* a) { return a->name() == kGeoNameAttr; }), attributes.end());

    return attributes;
}

// A VDB primitive's grid carried into its prim's space; the tree is shared.
GeoVDBGridConstPtr
volumeGridInPrimSpace(const GeoDetail& d,
                      std::size_t off,
                      const GfMatrix4d& toPrim)
{
    const GeoVDBGridConstPtr& grid = geoVDB(d, GeoOffset(off));

    return (toPrim == GfMatrix4d(1.)) ? grid : geoTransformedVDBGrid(grid, geoMatrixFromUsd(toPrim));
}

// The file of one volume's grids, in primitive order, each stored under volumeStoredName().
bool
ensureVolumeFile(const GeoDetail& d,
                 const std::vector<std::size_t>& primitives,
                 const std::vector<GeoVDBGridConstPtr>& primGrids,
                 const GeoAttribute* recorded,
                 const std::string& directory,
                 std::string* file,
                 std::string* error,
                 const GeoVDBAbortFunc& aborted)
{
    std::vector<GeoVDBStoredGrid> grids;
    grids.reserve(primitives.size() + 1);
    std::vector<const openvdb::GridBase*> bases;
    bases.reserve(primitives.size());
    for (std::size_t i = 0; i < primitives.size(); ++i) {
        grids.push_back(GeoVDBStoredGrid { primGrids[i].get(), volumeStoredName(d, recorded, GeoOffset(primitives[i])) });
        bases.push_back(primGrids[i] ? primGrids[i]->grid().get() : nullptr);
    }
    // The helper only serves MoonRay's emission binding; it is not a field of any primitive.
    const GeoVDBGridConstPtr ones = geoVDBOnesGrid(bases);
    if (ones) {
        grids.push_back(GeoVDBStoredGrid { ones.get(), kGeoVDBOnesGridName });
    }

    return geoEnsureVDBFile(grids, directory, file, error, aborted);
}

const GeoAttribute*
usdSourceAttribute(const GeoDetail& d,
                   GeoAttribClassEnum cls)
{
    const GeoAttribute* a = d.findAttribute(cls, kGeoUsdSourcePathAttr);

    return (a && (a->storage() == eGeoStorageString) && (a->tupleSize() == 1) && !a->isArray()) ? a : nullptr;
}

SdfPath resolvePathValue(std::string_view value,
                         const SdfPath& root,
                         bool prefixAbsolute);

// The listed path attributes of class @p cls that are single strings, in list order. With
// @p warnings, the listed attributes that are not are reported there.
std::vector<const GeoAttribute*>
pathAttributes(const GeoDetail& d,
               GeoAttribClassEnum cls,
               const std::vector<std::string>& names,
               std::vector<std::string>* warnings)
{
    std::vector<const GeoAttribute*> found;
    for (const std::string& name : names) {
        const GeoAttribute* a = d.findAttribute(cls, name);
        if (!a || (std::find(found.begin(), found.end(), a) != found.end())) {
            continue;
        }
        if ((a->storage() != eGeoStorageString) || (a->tupleSize() != 1) || a->isArray()) {
            if (warnings && (cls == eGeoAttribClassPrimitive)) {
                warnings->push_back("The primitive attribute " + name + " is not a single string; it does not place primitives");
            }
            continue;
        }
        found.push_back(a);
    }

    return found;
}

// Whether every element at @p offsets of the scalar attribute @p a holds one value.
bool
holdsOneValue(const GeoAttribute& a,
              const std::vector<std::size_t>& offsets)
{
    if (offsets.empty() || a.isArray()) {
        return false;
    }
    const std::size_t first = offsets.front();
    for (std::size_t off : offsets) {
        for (int c = 0; c < a.tupleSize(); ++c) {
            bool same = true;
            switch (a.storage()) {
            case eGeoStorageInt32:
                same = a.get<std::int32_t>(off, c) == a.get<std::int32_t>(first, c);
                break;
            case eGeoStorageInt64:
                same = a.get<std::int64_t>(off, c) == a.get<std::int64_t>(first, c);
                break;
            case eGeoStorageFloat32:
                same = a.get<float>(off, c) == a.get<float>(first, c);
                break;
            case eGeoStorageFloat64:
                same = a.get<double>(off, c) == a.get<double>(first, c);
                break;
            case eGeoStorageString:
                same = a.getString(off, c) == a.getString(first, c);
                break;
            case eGeoStorageDict:
                same = *a.getDict(off, c) == *a.getDict(first, c);
                break;
            }
            if (!same) {
                return false;
            }
        }
    }

    return true;
}

// Whether every element at @p offsets of the numeric attribute @p a holds the attribute's default.
bool
holdsDefault(const GeoAttribute& a,
             const std::vector<std::size_t>& offsets)
{
    if (a.isArray()) {
        return false;
    }
    const auto check = [&](auto zero) {
        using T = decltype(zero);
        std::array<T, GeoAttribute::kMaxTupleSize> fallback {};
        const std::span<T> tuple(fallback.data(), std::size_t(a.tupleSize()));
        a.getDefault<T>(tuple);
        for (std::size_t off : offsets) {
            for (int c = 0; c < a.tupleSize(); ++c) {
                if (a.get<T>(off, c) != tuple[std::size_t(c)]) {
                    return false;
                }
            }
        }

        return true;
    };
    switch (a.storage()) {
    case eGeoStorageInt32:
        return check(std::int32_t());
    case eGeoStorageInt64:
        return check(std::int64_t());
    case eGeoStorageFloat32:
        return check(float());
    case eGeoStorageFloat64:
        return check(double());
    case eGeoStorageString:
    case eGeoStorageDict:
        break;
    }

    return false;
}

// holdsOneValue() for a 3-component float direction, within the rounding the export's unchanged
// check allows, as values carried through a transform differ by that much.
bool
holdsOneDirection(const GeoAttribute& a,
                  const std::vector<std::size_t>& offsets)
{
    if (offsets.empty() || a.isArray() || (a.tupleSize() != 3) || ((a.storage() != eGeoStorageFloat32) && (a.storage() != eGeoStorageFloat64))) {
        return holdsOneValue(a, offsets);
    }
    const auto at = [&](std::size_t off) {
        GfVec3d v;
        for (int c = 0; c < 3; ++c) {
            v[c] = (a.storage() == eGeoStorageFloat32) ? double(a.get<float>(off, c)) : a.get<double>(off, c);
        }

        return v;
    };
    const GfVec3d first = at(offsets.front());
    for (std::size_t off : offsets) {
        const GfVec3d v = at(off);
        const double tolerance = 16. * FLT_EPSILON * std::max(first.GetLength(), v.GetLength());
        const GfVec3d delta = v - first;
        if ((std::abs(delta[0]) > tolerance) || (std::abs(delta[1]) > tolerance) || (std::abs(delta[2]) > tolerance)) {
            return false;
        }
    }

    return true;
}

bool
isPathAttributeName(const std::vector<std::string>& names,
                    const std::string& name)
{
    return std::find(names.begin(), names.end(), name) != names.end();
}

// Resolves an element's path from the first of a list of path attributes with a non-empty value,
// each distinct string resolved once.
class PathResolver {
public:
    // Relative values resolve under @p relativeRoot when it is set, and under @p root otherwise.
    PathResolver(std::vector<const GeoAttribute*> attributes,
                 const SdfPath& root,
                 bool prefixAbsolute,
                 const SdfPath& relativeRoot = SdfPath())
        : _attributes(std::move(attributes))
        , _root(root)
        , _relativeRoot(relativeRoot.IsEmpty() ? root : relativeRoot)
        , _prefixAbsolute(prefixAbsolute)
        , _cache(_attributes.size())
    {
    }

    bool empty() const
    {
        return _attributes.empty();
    }

    SdfPath operator()(GeoOffset off)
    {
        for (std::size_t i = 0; i < _attributes.size(); ++i) {
            const GeoAttribute& a = *_attributes[i];
            const std::int32_t s = a.get<std::int32_t>(std::size_t(off));
            if (s < 0) {
                continue;
            }
            Cache& c = _cache[i];
            if (std::size_t(s) >= c.paths.size()) {
                c.paths.resize(std::size_t(s) + 1);
                c.known.resize(std::size_t(s) + 1, 0);
            }
            if (!c.known[std::size_t(s)]) {
                const std::string_view value = a.getString(std::size_t(off));
                const bool relative = value.empty() || (value.front() != '/');
                c.paths[std::size_t(s)] = resolvePathValue(value, relative ? _relativeRoot : _root, _prefixAbsolute);
                c.known[std::size_t(s)] = 1;
            }
            if (!c.paths[std::size_t(s)].IsEmpty()) {
                return c.paths[std::size_t(s)];
            }
        }

        return SdfPath();
    }

private:
    struct Cache {
        std::vector<SdfPath> paths;
        std::vector<char> known;
    };

    std::vector<const GeoAttribute*> _attributes;
    SdfPath _root;
    SdfPath _relativeRoot;
    bool _prefixAbsolute;
    std::vector<Cache> _cache;
};

void
hashMatrix(Hash64& h,
           const GfMatrix4d& m)
{
    const double* data = m.GetArray();
    for (int i = 0; i < 16; ++i) {
        h.append(data[i]);
    }
}

// A path attribute value as a prim path: components made valid identifiers, relative values
// under @p root, and absolute ones too when @p prefixAbsolute. Empty when the value names nothing.
SdfPath
resolvePathValue(std::string_view value,
                 const SdfPath& root,
                 bool prefixAbsolute)
{
    SdfPath path = (!value.empty() && value.front() == '/' && !prefixAbsolute) ? SdfPath::AbsoluteRootPath() : root;
    bool any = false;
    std::size_t begin = 0;
    while (begin <= value.size()) {
        std::size_t end = value.find('/', begin);
        if (end == std::string_view::npos) {
            end = value.size();
        }
        if (end > begin) {
            const std::string component(value.substr(begin, end - begin));
            path = path.AppendChild(TfToken(TfMakeValidIdentifier(component)));
            any = true;
        }
        begin = end + 1;
    }

    return any ? path : SdfPath();
}

void
transpose16(double* m)
{
    for (int r = 0; r < 4; ++r) {
        for (int c = r + 1; c < 4; ++c) {
            std::swap(m[r * 4 + c], m[c * 4 + r]);
        }
    }
}

std::vector<std::size_t>
pagesOf(const std::vector<std::size_t>& offsets)
{
    std::vector<std::size_t> pages;
    pages.reserve(offsets.size() / kGeoPageSize + 1);
    for (std::size_t o : offsets) {
        const std::size_t p = o >> kGeoPageBits;
        if (pages.empty() || pages.back() != p) {
            pages.push_back(p);
        }
    }
    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());

    return pages;
}

void
hashPages(Hash64& h,
          const GeoAttribute& a,
          const std::vector<std::size_t>& pages)
{
    if (a.storage() == eGeoStorageString || a.storage() == eGeoStorageDict || a.isArray()) {
        h.append(a.contentHash());

        return;
    }
    const GeoPagedColumn& column = a.values();
    for (std::size_t p : pages) {
        h.append(U64(p));
        h.append(p < column.pageCount() ? column.page(p)->contentHash() : U64(0));
    }
}

// Exact byte equality, so that a value built from either page is the same to the bit.
bool
samePageContent(const GeoPageConstPtr& a,
                const GeoPageConstPtr& b)
{
    if (a == b) {
        return true;
    }
    if (!a || !b || (a->elementBytes() != b->elementBytes())) {
        return false;
    }
    if (a->isConstant() == b->isConstant()) {
        return std::memcmp(a->data(), b->data(), a->storedBytes()) == 0;
    }
    const GeoPage& constant = a->isConstant() ? *a : *b;
    const GeoPage& dense = a->isConstant() ? *b : *a;
    for (std::size_t i = 0; i < kGeoPageSize; ++i) {
        if (std::memcmp(dense.element(i), constant.data(), constant.elementBytes()) != 0) {
            return false;
        }
    }

    return true;
}

bool
samePagesAt(const GeoPagedColumn& a,
            const GeoPagedColumn& b,
            const std::vector<std::size_t>& pages)
{
    if (&a == &b) {
        return true;
    }
    for (std::size_t p : pages) {
        const bool inA = p < a.pageCount();
        if (inA != (p < b.pageCount())) {
            return false;
        }
        if (inA && !samePageContent(a.page(p), b.page(p))) {
            return false;
        }
    }

    return true;
}

// What hashPages() hashes of @p a and @p b is equal, compared rather than hashed.
bool
samePagesAt(const GeoAttribute& a,
            const GeoAttribute& b,
            const std::vector<std::size_t>& pages)
{
    if (&a == &b) {
        return true;
    }
    if ((a.storage() != b.storage()) || (a.tupleSize() != b.tupleSize()) || (a.typeInfo() != b.typeInfo()) || (a.isArray() != b.isArray())) {
        return false;
    }
    if (a.storage() == eGeoStorageString || a.storage() == eGeoStorageDict || a.isArray()) {
        return a.contentHash() == b.contentHash();
    }

    return samePagesAt(a.values(), b.values(), pages);
}

bool
sameColumn(const GeoAttribute& a,
           const GeoAttribute& b)
{
    if (&a == &b) {
        return true;
    }
    const GeoPagedColumn& ca = a.values();
    const GeoPagedColumn& cb = b.values();
    if ((ca.size() != cb.size()) || (ca.pageCount() != cb.pageCount()) || (ca.elementBytes() != cb.elementBytes())) {
        return false;
    }
    for (std::size_t p = 0; p < ca.pageCount(); ++p) {
        if (!samePageContent(ca.page(p), cb.page(p))) {
            return false;
        }
    }

    return true;
}

bool
sameGroup(const GeoElementGroup* a,
          const GeoElementGroup* b)
{
    return (a == b) || (a && b && (a->contentHash() == b->contentHash()));
}

// Raw component storage for one attribute over @p offsets, 8-byte aligned.
std::vector<std::uint64_t>
gatherComponents(const GeoAttribute& a,
                 const std::vector<std::size_t>& offsets)
{
    const std::size_t scalars = offsets.size() * std::size_t(a.tupleSize());
    std::vector<std::uint64_t> flat((scalars * storageBytes(a.storage()) + 7) / 8, 0);
    const std::span<const std::size_t> at(offsets.data(), offsets.size());
    switch (a.storage()) {
    case eGeoStorageInt32:
        a.copyDense<std::int32_t>(at, std::span<std::int32_t>(reinterpret_cast<std::int32_t*>(flat.data()), scalars));
        break;
    case eGeoStorageInt64:
        a.copyDense<std::int64_t>(at, std::span<std::int64_t>(reinterpret_cast<std::int64_t*>(flat.data()), scalars));
        break;
    case eGeoStorageFloat32:
        a.copyDense<float>(at, std::span<float>(reinterpret_cast<float*>(flat.data()), scalars));
        break;
    case eGeoStorageFloat64:
        a.copyDense<double>(at, std::span<double>(reinterpret_cast<double*>(flat.data()), scalars));
        break;
    case eGeoStorageDict:
    case eGeoStorageString:
        break;
    }

    return flat;
}

VtVec3fArray
gatherPositions(const GeoDetail& d,
                const std::vector<std::size_t>& offsets)
{
    VtVec3fArray out(offsets.size());
    const GeoAttribute& p = d.position();
    if (p.storage() == eGeoStorageFloat32) {
        p.copyDense<float>(std::span<const std::size_t>(offsets.data(), offsets.size()),
                           std::span<float>(reinterpret_cast<float*>(out.data()), offsets.size() * 3));
    } else {
        std::vector<double> tmp(offsets.size() * 3);
        p.copyDense<double>(std::span<const std::size_t>(offsets.data(), offsets.size()), std::span<double>(tmp));
        for (std::size_t i = 0; i < offsets.size(); ++i) {
            out[i] = GfVec3f(float(tmp[i * 3]), float(tmp[i * 3 + 1]), float(tmp[i * 3 + 2]));
        }
    }

    return out;
}

std::vector<GfVec3d>
gatherPositionsDouble(const GeoDetail& d,
                      const std::vector<std::size_t>& offsets)
{
    std::vector<GfVec3d> out(offsets.size());
    const GeoAttribute& p = d.position();
    if (p.storage() == eGeoStorageFloat32) {
        std::vector<float> tmp(offsets.size() * 3);
        p.copyDense<float>(std::span<const std::size_t>(offsets.data(), offsets.size()), std::span<float>(tmp));
        for (std::size_t i = 0; i < offsets.size(); ++i) {
            out[i] = GfVec3d(tmp[i * 3], tmp[i * 3 + 1], tmp[i * 3 + 2]);
        }
    } else {
        p.copyDense<double>(std::span<const std::size_t>(offsets.data(), offsets.size()),
                            std::span<double>(reinterpret_cast<double*>(out.data()), offsets.size() * 3));
    }

    return out;
}

VtVec3fArray
extentOf(const VtVec3fArray& points)
{
    VtVec3fArray extent(2, GfVec3f(0.f));
    if (points.empty()) {
        return extent;
    }
    GfVec3f lo = points[0];
    GfVec3f hi = points[0];
    for (const GfVec3f& p : points) {
        for (int c = 0; c < 3; ++c) {
            lo[c] = std::min(lo[c], p[c]);
            hi[c] = std::max(hi[c], p[c]);
        }
    }
    extent[0] = lo;
    extent[1] = hi;

    return extent;
}

template <class F>
void
forEachLive(const GeoIndexMap& map,
            F&& f)
{
    const GeoIndex n = map.size();
    for (GeoIndex i = 0; i < n; ++i) {
        f(map.offsetFromIndex(i));
    }
}

// Whether the element's kGeoUsdSourcePathAttr names @p path, so that it goes back to its own prim.
bool
namesSource(const GeoAttribute* source,
            std::size_t off,
            const SdfPath& path)
{
    return source && !path.IsEmpty() && (source->getString(off) == path.GetString());
}

// The read roots kGeoUsdRootPathAttr names. Each has a frame, the prim that new geometry placed
// beneath it shares the root's detail-to-world transform with: the root itself, or its parent
// when the root is a gprim, as new geometry goes beside a gprim rather than inside it.
struct DetailRoots {
    std::map<SdfPath, GfMatrix4d> frames;
    // Where relative path values resolve: the frame of the only root, empty with several.
    SdfPath relativeBase;

    // The deepest frame holding @p path, empty when none does.
    SdfPath frameFor(const SdfPath& path,
                     GfMatrix4d* detailToWorld) const
    {
        SdfPath found;
        for (const auto& frame : frames) {
            if (path.HasPrefix(frame.first) && (found.IsEmpty() || frame.first.HasPrefix(found))) {
                found = frame.first;
                *detailToWorld = frame.second;
            }
        }

        return found;
    }
};

DetailRoots
detailRoots(const GeoDetail& d)
{
    DetailRoots out;
    std::map<SdfPath, GfMatrix4d> roots;
    std::set<SdfPath> gprimRoots;
    for (const GeoAttribClassEnum cls : { eGeoAttribClassPrimitive, eGeoAttribClassPoint }) {
        const GeoAttribute* root = d.findAttribute(cls, kGeoUsdRootPathAttr);
        if (!root || (root->storage() != eGeoStorageString) || (root->tupleSize() != 1) || root->isArray()) {
            continue;
        }
        const GeoAttribute* source = usdSourceAttribute(d, cls);
        std::set<std::pair<std::int32_t, std::int32_t>> seen;
        forEachLive(cls == eGeoAttribClassPrimitive ? d.primitiveMap() : d.pointMap(), [&](GeoOffset off) {
            const std::int32_t r = root->get<std::int32_t>(std::size_t(off));
            const std::int32_t s = source ? source->get<std::int32_t>(std::size_t(off)) : 0;
            if ((r <= 0) || !seen.insert(std::make_pair(r, s)).second) {
                return;
            }
            const std::string text(root->getString(std::size_t(off)));
            if (!SdfPath::IsValidPathString(text)) {
                return;
            }
            const SdfPath path(text);
            if (!path.IsAbsolutePath() || !path.IsPrimPath()) {
                return;
            }
            roots.emplace(path, recordedMatrix(d, cls, kGeoUsdRootXformAttr, std::size_t(off)));
            if (namesSource(source, std::size_t(off), path)) {
                gprimRoots.insert(path);
            }
        });
    }
    for (const auto& root : roots) {
        out.frames.emplace(gprimRoots.count(root.first) ? root.first.GetParentPath() : root.first, root.second);
    }
    if (roots.size() == 1) {
        out.relativeBase = out.frames.begin()->first;
    }

    return out;
}

// The prims the read recorded as being in the scene it read (source paths, read roots, the
// listed read prims, packed USD paths), with all their ancestors.
std::set<SdfPath>
recordedScenePrims(const GeoDetail& d,
                   const std::vector<std::string>& readPrims)
{
    std::set<SdfPath> out;
    const auto add = [&out](std::string_view text) {
        if (text.empty() || !SdfPath::IsValidPathString(std::string(text))) {
            return;
        }
        const SdfPath path { std::string(text) };
        if (!path.IsAbsolutePath() || !path.IsPrimPath()) {
            return;
        }
        for (SdfPath at = path; !at.IsEmpty() && (at != SdfPath::AbsoluteRootPath()); at = at.GetParentPath()) {
            if (!out.insert(at).second) {
                break;
            }
        }
    };
    for (const GeoAttribClassEnum cls : { eGeoAttribClassPrimitive, eGeoAttribClassPoint }) {
        for (const char* name : { kGeoUsdSourcePathAttr, kGeoUsdRootPathAttr }) {
            const GeoAttribute* a = d.findAttribute(cls, name);
            if (!a || (a->storage() != eGeoStorageString) || (a->tupleSize() != 1) || a->isArray()) {
                continue;
            }
            std::set<std::int32_t> seen;
            forEachLive(cls == eGeoAttribClassPrimitive ? d.primitiveMap() : d.pointMap(), [&](GeoOffset off) {
                const std::int32_t index = a->get<std::int32_t>(std::size_t(off));
                if ((index > 0) && seen.insert(index).second) {
                    add(a->getString(std::size_t(off)));
                }
            });
        }
    }
    forEachLive(d.primitiveMap(), [&](GeoOffset off) {
        if (d.primitiveType(off) == eGeoPrimitivePackedUSD) {
            add(geoPackedUSDPath(d, off));
        }
    });
    for (const std::string& text : readPrims) {
        add(text);
    }

    return out;
}

// The USD properties listed in kGeoUsdReadAttributesAttr that options blocks: those whose
// attributes no class of the detail still holds and that options.attributes matches. Sorted.
std::vector<TfToken>
removedReadAttributes(const GeoDetail& d,
                      const GeoUsdConvertOptions& options)
{
    std::vector<TfToken> out;
    if ((options.mode != eGeoUsdModeEditSourcePrims) || !options.blockRemovedAttributes) {
        return out;
    }
    const GeoAttribute* read = d.findAttribute(eGeoAttribClassDetail, kGeoUsdReadAttributesAttr);
    if (!read || (read->storage() != eGeoStorageString) || !read->isArray() || (d.elementOffsetSize(eGeoAttribClassDetail) == 0)) {
        return out;
    }
    std::vector<std::string> entries;
    read->getStringArray(0, entries);
    // A property two reads took into different attributes stays while either attribute does.
    std::map<std::string, bool> removed;
    for (const std::string& entry : entries) {
        const std::size_t space = entry.find(' ');
        if ((space == std::string::npos) || (space == 0) || (space + 1 == entry.size())) {
            continue;
        }
        const std::string property = entry.substr(0, space);
        const std::string name = entry.substr(space + 1);
        if (!SdfPath::IsValidNamespacedIdentifier(property)) {
            continue;
        }
        bool held = false;
        for (GeoAttribClassEnum cls : { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive, eGeoAttribClassDetail }) {
            held = held || (d.findAttribute(cls, name) != nullptr);
        }
        const bool blocks = !held && geoNameMatchesPattern(options.attributes, name);
        const auto it = removed.find(property);
        if (it == removed.end()) {
            removed.emplace(property, blocks);
        } else {
            it->second = it->second && blocks;
        }
    }
    for (const auto& [property, blocks] : removed) {
        if (blocks) {
            out.emplace_back(property);
        }
    }

    return out;
}

// Whether two transforms differ by no more than rounding.
bool
sameTransform(const GfMatrix4d& a,
              const GfMatrix4d& b)
{
    double scale = 1.;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            scale = std::max(scale, std::max(std::abs(a[r][c]), std::abs(b[r][c])));
        }
    }
    const double tolerance = 1e-10 * scale;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            if (std::abs(a[r][c] - b[r][c]) > tolerance) {
                return false;
            }
        }
    }

    return true;
}

// USD dictionaries have no array of dictionaries, so one is a dictionary keyed by index with
// this marker entry.
const char* const kDictArrayMarker = "natron:dictArray";
const char* const kDictPrimvarTag = "natron:dict";

VtDictionary
geoDictToVt(const GeoDict& dict);

VtValue
geoDictValueToVt(const GeoDictValue& v)
{
    switch (v.type()) {
    case eGeoDictValueTypeInt:
        return VtValue(v.asInt());
    case eGeoDictValueTypeFloat:
        return VtValue(v.asFloat());
    case eGeoDictValueTypeString:
        return VtValue(v.asString());
    case eGeoDictValueTypeIntArray: {
        const std::vector<std::int64_t>& a = v.asIntArray();

        return VtValue(VtArray<std::int64_t>(a.begin(), a.end()));
    }
    case eGeoDictValueTypeFloatArray: {
        const std::vector<double>& a = v.asFloatArray();

        return VtValue(VtArray<double>(a.begin(), a.end()));
    }
    case eGeoDictValueTypeStringArray: {
        const std::vector<std::string>& a = v.asStringArray();

        return VtValue(VtStringArray(a.begin(), a.end()));
    }
    case eGeoDictValueTypeDict:
        return VtValue(geoDictToVt(*v.asDict()));
    case eGeoDictValueTypeDictArray: {
        VtDictionary array;
        array[kDictArrayMarker] = VtValue(true);
        const std::vector<GeoDictConstPtr>& list = v.asDictArray();
        for (std::size_t i = 0; i < list.size(); ++i) {
            array[std::to_string(i)] = VtValue(geoDictToVt(*list[i]));
        }

        return VtValue(array);
    }
    }

    return VtValue();
}

VtDictionary
geoDictToVt(const GeoDict& dict)
{
    VtDictionary out;
    for (const GeoDict::Entry& e : dict.entries()) {
        out[e.first] = geoDictValueToVt(e.second);
    }

    return out;
}

bool
geoDictFromVt(const VtDictionary& in,
              GeoDictConstPtr* out);

bool
geoDictValueFromVt(const VtValue& v,
                   GeoDictValue* out)
{
    if (v.IsHolding<std::int64_t>()) {
        *out = GeoDictValue(v.UncheckedGet<std::int64_t>());
    } else if (v.IsHolding<int>()) {
        *out = GeoDictValue(std::int64_t(v.UncheckedGet<int>()));
    } else if (v.IsHolding<bool>()) {
        *out = GeoDictValue(std::int64_t(v.UncheckedGet<bool>() ? 1 : 0));
    } else if (v.IsHolding<double>()) {
        *out = GeoDictValue(v.UncheckedGet<double>());
    } else if (v.IsHolding<float>()) {
        *out = GeoDictValue(double(v.UncheckedGet<float>()));
    } else if (v.IsHolding<std::string>()) {
        *out = GeoDictValue(v.UncheckedGet<std::string>());
    } else if (v.IsHolding<TfToken>()) {
        *out = GeoDictValue(v.UncheckedGet<TfToken>().GetString());
    } else if (v.IsHolding<VtArray<std::int64_t>>()) {
        const VtArray<std::int64_t>& a = v.UncheckedGet<VtArray<std::int64_t>>();
        *out = GeoDictValue(std::vector<std::int64_t>(a.begin(), a.end()));
    } else if (v.IsHolding<VtIntArray>()) {
        const VtIntArray& a = v.UncheckedGet<VtIntArray>();
        *out = GeoDictValue(std::vector<std::int64_t>(a.begin(), a.end()));
    } else if (v.IsHolding<VtArray<double>>()) {
        const VtArray<double>& a = v.UncheckedGet<VtArray<double>>();
        *out = GeoDictValue(std::vector<double>(a.begin(), a.end()));
    } else if (v.IsHolding<VtFloatArray>()) {
        const VtFloatArray& a = v.UncheckedGet<VtFloatArray>();
        *out = GeoDictValue(std::vector<double>(a.begin(), a.end()));
    } else if (v.IsHolding<VtStringArray>()) {
        const VtStringArray& a = v.UncheckedGet<VtStringArray>();
        *out = GeoDictValue(std::vector<std::string>(a.begin(), a.end()));
    } else if (v.IsHolding<VtDictionary>()) {
        const VtDictionary& d = v.UncheckedGet<VtDictionary>();
        if (d.count(kDictArrayMarker)) {
            std::vector<GeoDictConstPtr> list;
            for (std::size_t i = 0; i + 1 < d.size(); ++i) {
                const auto item = d.find(std::to_string(i));
                GeoDictConstPtr element;
                if (item == d.end() || !item->second.IsHolding<VtDictionary>() || !geoDictFromVt(item->second.UncheckedGet<VtDictionary>(), &element)) {
                    return false;
                }
                list.push_back(std::move(element));
            }
            *out = GeoDictValue(std::move(list));
        } else {
            GeoDictConstPtr nested;
            if (!geoDictFromVt(d, &nested)) {
                return false;
            }
            *out = GeoDictValue(std::move(nested));
        }
    } else {
        return false;
    }

    return true;
}

bool
geoDictFromVt(const VtDictionary& in,
              GeoDictConstPtr* out)
{
    std::vector<GeoDict::Entry> entries;
    entries.reserve(in.size());
    for (const auto& kv : in) {
        GeoDictValue value;
        if (!geoDictValueFromVt(kv.second, &value)) {
            return false;
        }
        entries.emplace_back(kv.first, std::move(value));
    }
    try {
        *out = GeoDict::make(std::move(entries));
    } catch (const std::invalid_argument&) {
        return false;
    }

    return true;
}

VtDictionary
dictPrimvarCustomData()
{
    VtDictionary tag;
    tag["dict"] = VtValue(true);
    VtDictionary out;
    out["natron"] = VtValue(tag);

    return out;
}

// Whether every one of @p offsets holds the same dict.
bool
uniformDict(const GeoAttribute& a,
            const std::vector<std::size_t>& offsets)
{
    if (offsets.empty()) {
        return false;
    }
    const GeoDictConstPtr first = a.getDict(offsets.front());
    for (std::size_t off : offsets) {
        if (!(*a.getDict(off) == *first)) {
            return false;
        }
    }

    return true;
}

} // namespace

float
geoUsdWidthPadding(const VtValue& widths)
{
    float widest = 0.f;
    if (widths.IsHolding<VtFloatArray>()) {
        for (const float width : widths.UncheckedGet<VtFloatArray>()) {
            widest = std::max(widest, width);
        }
    }

    return 0.5f * widest;
}

GeoUsdPointPadding::GeoUsdPointPadding(const VtValue& widths,
                                       bool points,
                                       std::size_t pointCount)
    : _uniform(geoUsdWidthPadding(widths))
{
    if (points && (pointCount > 1) && widths.IsHolding<VtFloatArray>() && (widths.UncheckedGet<VtFloatArray>().size() == pointCount)) {
        _widths = widths.UncheckedGet<VtFloatArray>();
    }
}

GfMatrix4d
geoUsdMatrix(const GeoMatrix4& m)
{
    GfMatrix4d out;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            out[r][c] = m[std::size_t(c * 4 + r)];
        }
    }

    return out;
}

namespace {

// The volume files of @p source and of the packed geometry inside it not in @p visited yet, grouped
// into volumes as GeoUsdConvert groups them; @p nested for packed geometry, as build() takes it.
bool
ensureVolumeFilesOf(const GeoDetail& source,
                    const GeoUsdConvertOptions& options,
                    const GeoVDBAbortFunc& aborted,
                    std::string* directory,
                    std::set<const GeoDetail*>* visited,
                    bool nested)
{
    GeoDetailConstPtr unpacked;
    if (options.packedMode == eGeoUsdPackedUnpack) {
        bool hasPacked = false;
        forEachLive(source.primitiveMap(), [&](GeoOffset off) {
            hasPacked = hasPacked || source.primitiveType(off) == eGeoPrimitivePackedGeometry;
        });
        if (hasPacked) {
            std::vector<std::string> ignored;
            unpacked = std::make_shared<const GeoDetail>(geoUnpackPackedGeometry(source, &ignored));
        }
    }
    const GeoDetail& d = unpacked ? *unpacked : source;
    const DetailRoots roots = nested ? DetailRoots() : detailRoots(d);
    PathResolver volumePath(volumePathAttributes(pathAttributes(d, eGeoAttribClassPrimitive, options.pathAttributes, nullptr)), options.rootPath, nested || options.prefixAbsolutePaths, roots.relativeBase);
    const GeoAttribute* sourcePath = nested ? nullptr : usdSourceAttribute(d, eGeoAttribClassPrimitive);
    const GeoAttribute* recorded = recordedFieldAttribute(d);
    VolumeSplitter splitter;
    std::map<std::pair<SdfPath, std::size_t>, std::size_t> byVolume;
    std::vector<std::vector<std::size_t>> volumes;
    std::vector<std::vector<GeoVDBGridConstPtr>> volumeGrids;
    std::vector<GeoDetailConstPtr> contained;
    forEachLive(d.primitiveMap(), [&](GeoOffset off) {
        const GeoPrimitiveTypeEnum type = d.primitiveType(off);
        if (type == eGeoPrimitivePackedGeometry) {
            GeoDetailConstPtr inside = geoPackedDetail(d, off);
            if (inside && visited->insert(inside.get()).second) {
                contained.push_back(std::move(inside));
            }

            return;
        }
        if (type != eGeoPrimitiveVDB) {
            return;
        }
        const SdfPath path = volumePath.empty() ? SdfPath() : volumePath(off);
        const std::size_t volume = splitter.place(path, volumeFieldToken(d, recorded, off));
        const auto it = byVolume.emplace(std::make_pair(path, volume), volumes.size()).first;
        if (it->second == volumes.size()) {
            volumes.emplace_back();
            volumeGrids.emplace_back();
        }
        volumes[it->second].push_back(std::size_t(off));
        // As GeoUsdConvert::toPrimSpace() for a primitive going back to its own source prim;
        // the other cases depend on the output's hierarchy and are taken as already in prim space.
        const GfMatrix4d toPrim = (options.placeAtSource && namesSource(sourcePath, std::size_t(off), path)) ? relativeTo(GfMatrix4d(1.), recordedMatrix(d, eGeoAttribClassPrimitive, kGeoUsdXformAttr, std::size_t(off))) : GfMatrix4d(1.);
        volumeGrids[it->second].push_back(volumeGridInPrimSpace(d, std::size_t(off), toPrim));
    });
    if (!volumes.empty() && directory->empty()) {
        *directory = volumeDirectoryOf(options);
    }
    for (std::size_t v = 0; v < volumes.size(); ++v) {
        if (aborted && aborted()) {
            return false;
        }
        std::string file;
        std::string error;
        if (!ensureVolumeFile(d, volumes[v], volumeGrids[v], recorded, *directory, &file, &error, aborted) && aborted && aborted()) {
            return false;
        }
    }
    for (const GeoDetailConstPtr& inside : contained) {
        if (!ensureVolumeFilesOf(*inside, options, aborted, directory, visited, true)) {
            return false;
        }
    }

    return true;
}

} // namespace

bool
geoUsdEnsureVolumeFiles(const GeoDetail& detail,
                        const GeoUsdConvertOptions& options,
                        const GeoVDBAbortFunc& aborted)
{
    std::string directory;
    std::set<const GeoDetail*> visited;

    return ensureVolumeFilesOf(detail, options, aborted, &directory, &visited, false);
}

GeoMatrix4
geoMatrixFromUsd(const GfMatrix4d& m)
{
    GeoMatrix4 out {};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            out[std::size_t(r * 4 + c)] = m[c][r];
        }
    }

    return out;
}

static bool
isTopologyProperty(const TfToken& name)
{
    return name == UsdGeomTokens->faceVertexCounts || name == UsdGeomTokens->faceVertexIndices || name == UsdGeomTokens->curveVertexCounts;
}

enum GeoUsdPlanSourceEnum {
    eGeoUsdSourceBuiltin = 0,
    eGeoUsdSourceStatic,
    eGeoUsdSourceAttribute,
    eGeoUsdSourceGroup,
};

struct GeoUsdConvert::PropertyPlan {
    TfToken name;
    SdfValueTypeName typeName;
    SdfVariability variability = SdfVariabilityVarying;
    TfToken interpolation;
    int elementSize = 0;
    GeoUsdPlanSourceEnum source = eGeoUsdSourceBuiltin;
    GeoAttribClassEnum cls = eGeoAttribClassPoint;
    std::string attribute;
    const GeoUsdType* type = nullptr;
    bool toTexCoord2 = false;
    bool toFloat32 = false;
    // pscale is a radius and widths a diameter.
    bool radiusToWidth = false;
    bool dictJson = false;
    VtValue staticDefault;
    bool relationship = false;
    SdfPathVector targets;
    bool asset = false;
    bool boolean = false;
    // The values are distinct ones, indexed by the property named isIndices.
    bool indexed = false;
    bool isIndices = false;
    // Authored once from the first time authored, not time sampled.
    bool defaultOnly = false;
    // One element, the first, for the whole prim.
    bool firstOnly = false;
    // With firstOnly, that element as a scalar rather than a one-element array.
    bool singleValue = false;
    // A custom attribute rather than a schema property or primvar.
    bool custom = false;
    // Set when the values go back one per element of this class coarser than cls, as the
    // input's interpolation had them: each such element's own elements of cls hold one value.
    std::optional<GeoAttribClassEnum> coarseClass;
    // Over an input prim with no value of its own, the prim's elements hold only the default of an
    // attribute other elements set, as a merge leaves an input that lacked it: not an edit.
    bool fillOnly = false;
};

struct GeoUsdConvert::SpecEntry {
    SdfSpecType type = SdfSpecTypeUnknown;
    std::int32_t partition = -1;
    // When set, the spec belongs to that prototype of the partition, which answers for it.
    std::int32_t prototype = -1;
    std::vector<std::pair<TfToken, VtValue>> fields;
    bool lazyDefault = false;
    bool defaultOnly = false;
    TfTokenVector primChildren;
    TfTokenVector properties;

    void set(const TfToken& name,
             VtValue value)
    {
        for (auto& f : fields) {
            if (f.first == name) {
                f.second = std::move(value);

                return;
            }
        }
        fields.emplace_back(name, std::move(value));
    }

    void erase(const TfToken& name)
    {
        for (auto it = fields.begin(); it != fields.end(); ++it) {
            if (it->first == name) {
                fields.erase(it);

                return;
            }
        }
    }

    const VtValue* get(const TfToken& name) const
    {
        for (const auto& f : fields) {
            if (f.first == name) {
                return &f.second;
            }
        }

        return nullptr;
    }
};

struct GeoUsdConvert::Partition {
    SdfPath path;
    GeoUsdPrimKindEnum kind = eGeoUsdPrimMesh;
    // The path value before per-type children were split off, for the warning.
    SdfPath requestedPath;
    std::vector<std::size_t> primitives;
    std::vector<std::size_t> points;
    std::vector<PropertyPlan> properties;
    std::vector<std::pair<TfToken, std::string>> subsets;
    // The face subsets options.subsetAttributes splits a mesh into, and the type of each family.
    struct AttributeSubset {
        TfToken name;
        TfToken family;
        VtValue value;
        VtIntArray indices;
    };
    std::vector<AttributeSubset> attributeSubsets;
    std::vector<std::pair<TfToken, TfToken>> subsetFamilies;
    // Materials bound from the string attributes: the whole prim's when boundMaterial is set,
    // otherwise those of the face subsets, and the Materials referenced beneath the prim.
    struct MaterialSubset {
        TfToken name;
        SdfPath material;
        VtIntArray indices;
    };
    struct MaterialRef {
        TfToken name;
        std::string file;
        SdfPath prim;
    };
    SdfPath boundMaterial;
    std::vector<MaterialSubset> materialSubsets;
    std::vector<MaterialRef> materialRefs;
    // Metadata and properties read from the kGeoUsd*Attr attributes.
    struct PrimState {
        bool hasActive = false;
        bool active = true;
        TfToken visibility;
        TfToken purpose;
        TfToken kind;
        SdfPathVector inherits;
        SdfPathVector specializes;
        std::vector<TfToken> apiSchemas;
    };
    PrimState state;
    // The type a kGeoUsdPrimTypeAttr point gives its prim.
    TfToken primType;
    // A mesh of catmullClark subdivision polygons.
    bool subdivision = false;
    // The prim's own transform, and each native instance's, is written as XformCommonAPI ops.
    bool commonTransform = false;
    std::vector<char> instanceCommon;
    // The prim holding the prototypes of an instancer or of native instances.
    SdfPath prototypesPath;
    // Dict attributes the prim carries whole, and the names the reader may take back.
    VtDictionary customData;
    std::vector<std::string> detailDictKeys;
    std::vector<std::string> primitiveDictKeys;
    std::vector<std::int32_t> instancePrototype;
    std::vector<GeoDetailConstPtr> prototypeDetails;
    std::vector<std::shared_ptr<const GeoUsdConvert>> prototypes;
    // Which of its path's volumes a volume partition is, in primitive order.
    std::size_t volume = 0;
    // Per primitive of a volume: its field's name, its field prim and its grid's index among the
    // same-named grids of the volume's file.
    std::vector<TfToken> fields;
    std::vector<SdfPath> fieldPrims;
    std::vector<int> fieldIndices;
    // Per primitive of a volume: its grid carried into the prim's space.
    std::vector<GeoVDBGridConstPtr> volumeGrids;
    // The file of all of a volume's grids, empty when unwritten.
    std::string volumeFile;
    // The input holds this prim, and with the type this partition authors.
    bool onInput = false;
    bool sameTypeOnInput = false;
    // Some of its geometry was read from USD (kGeoUsdSourcePathAttr).
    bool readFromUsd = false;
    // An over of the input's prim that some of its geometry was read from (eGeoUsdModeEditSourcePrims).
    bool editsSource = false;
    // An over rather than a def, and one carrying the transform only.
    bool overlay = false;
    bool transformOnly = false;
    // Some of its geometry goes back to the prim it was read from (its kGeoUsdSourcePathAttr is path).
    bool namesSource = false;
    // The read root's frame its geometry without a source is in, empty for world space, with that
    // frame's detail-to-world transform when transforms are adjusted for the input.
    SdfPath frameRoot;
    GfMatrix4d detailToWorld = GfMatrix4d(1.);
    // The prim's world transform, and what carries geometry without a source into its space.
    GfMatrix4d world = GfMatrix4d(1.);
    GfMatrix4d unsourcedToPrim = GfMatrix4d(1.);
    // A packed USD primitive whose transform is the input's within rounding, so none is written.
    bool unmoved = false;

    mutable std::mutex mutex;
    mutable std::shared_ptr<const GeoUsdValueMap> values;
    mutable bool hasSignature = false;
    mutable U64 signature = 0;
    mutable bool hasStructure = false;
    mutable U64 structure = 0;
    mutable std::shared_ptr<const PartitionPages> pages;
    // A mesh's points in USD point order, kept so that a rebuild with the same topology skips the sort.
    mutable std::shared_ptr<const std::vector<std::size_t>> meshPoints;
    // Values of the predecessor that the next build takes instead of rebuilding them.
    mutable std::shared_ptr<const GeoUsdValueMap> carried;
};

// The pages of each attribute class the partition reads.
struct GeoUsdConvert::PartitionPages {
    std::vector<std::size_t> primitives;
    std::vector<std::size_t> vertices;
    std::vector<std::size_t> points;

    bool operator==(const PartitionPages& other) const
    {
        return primitives == other.primitives && vertices == other.vertices && points == other.points;
    }
};

GeoUsdConvert::GeoUsdConvert(GeoDetailConstPtr detail,
                             GeoUsdConvertOptions options)
    : GeoUsdConvert(std::move(detail), std::move(options), false)
{
}

GeoUsdConvert::GeoUsdConvert(GeoDetailConstPtr detail,
                             GeoUsdConvertOptions options,
                             bool nested)
    : _detail(std::move(detail))
    , _options(std::move(options))
{
    if (!_detail) {
        _detail = std::make_shared<const GeoDetail>();
    }
    if (!_options.rootPath.IsAbsolutePath() || !_options.rootPath.IsPrimPath()) {
        _warnings.push_back("The root path " + _options.rootPath.GetString() + " is not an absolute prim path; /geo is used");
        _options.rootPath = SdfPath("/geo");
    }
    if (_options.reversePolygons && (_options.topology == eGeoUsdTopologyNone)) {
        // Reversed vertex values without the matching face indices would disagree with the input's own indices.
        _warnings.push_back("Reverse Polygon Vertex Ordering has no effect with Topology Attributes set to None");
        _options.reversePolygons = false;
    }
    build(nested);
    // The abort belongs to the render that built this conversion, which may be gone by the time
    // the conversion is authored or its options are reused for another.
    _options.aborted = GeoVDBAbortFunc();
}

GeoUsdConvert::~GeoUsdConvert()
{
}

void
GeoUsdConvert::build(bool nested)
{
    const Tokens& tk = tokens();

    if (!nested && _options.inputScene) {
        _removedAttributes = removedReadAttributes(*_detail, _options);
    }
    std::vector<std::string> readPrims;
    if (!nested && (_options.mode == eGeoUsdModeEditSourcePrims) && _options.deactivateRemovedPrimitives) {
        const GeoAttribute* read = _detail->findAttribute(eGeoAttribClassDetail, kGeoUsdReadPrimsAttr);
        if (read && (read->storage() == eGeoStorageString) && read->isArray() && (_detail->elementOffsetSize(eGeoAttribClassDetail) > 0)) {
            read->getStringArray(0, readPrims);
        }
    }
    if (_options.packedMode == eGeoUsdPackedUnpack) {
        bool hasPacked = false;
        const GeoDetail& source = *_detail;
        forEachLive(source.primitiveMap(), [&](GeoOffset off) {
            hasPacked = hasPacked || source.primitiveType(off) == eGeoPrimitivePackedGeometry;
        });
        if (hasPacked) {
            _detail = std::make_shared<const GeoDetail>(geoUnpackPackedGeometry(source, &_warnings));
        }
    }
    {
        // USD has only cubic Bezier curves; other orders go out as polylines.
        const GeoDetail& source = *_detail;
        GeoElementMask other(source.elementOffsetSize(eGeoAttribClassPrimitive), 0);
        bool anyOther = false;
        forEachLive(source.primitiveMap(), [&](GeoOffset off) {
            if (source.primitiveType(off) == eGeoPrimitiveBezierCurve && GeoBezierCurve(source, off).order() != 4) {
                other[std::size_t(off)] = 1;
                anyOther = true;
            }
        });
        if (anyOther) {
            GeoDetailBuilder builder(source);
            const std::size_t converted = geoBezierToPolylines(builder, &other, GeoCurveSampling());
            _detail = std::make_shared<const GeoDetail>(builder.finish());
            _warnings.push_back("Info: " + std::to_string(converted) + " Bezier curve(s) of an order other than 4 were written as linear curves at "
                                + std::to_string(kGeoDefaultCurveLod) + " segments per span");
        }
    }
    const GeoDetail& d = *_detail;

    if (nested) {
        _topPath = _options.rootPath;
        SpecEntry root;
        root.type = SdfSpecTypePrim;
        root.set(SdfFieldKeys->Specifier, VtValue(SdfSpecifierDef));
        root.set(SdfFieldKeys->TypeName, VtValue(tk.xform));
        _specs.emplace(_topPath, std::move(root));
        if (!_options.prototypeViewportLod.empty()) {
            addViewportLod(_topPath, _options.prototypeViewportLod, -1);
        }
    } else {
        _topPath = SdfPath::AbsoluteRootPath();
        SpecEntry root;
        root.type = SdfSpecTypePseudoRoot;
        _specs.emplace(_topPath, std::move(root));
    }

    const DetailRoots roots = nested ? DetailRoots() : detailRoots(d);
    if (!nested && editsInPlace() && !_options.inputScene) {
        std::vector<std::string> listed;
        const GeoAttribute* read = d.findAttribute(eGeoAttribClassDetail, kGeoUsdReadPrimsAttr);
        if (read && (read->storage() == eGeoStorageString) && read->isArray() && (d.elementOffsetSize(eGeoAttribClassDetail) > 0)) {
            read->getStringArray(0, listed);
        }
        _recordedPrims = recordedScenePrims(d, listed);
    }
    const std::vector<const GeoAttribute*> primitivePathAttributes = pathAttributes(d, eGeoAttribClassPrimitive, _options.pathAttributes, &_warnings);
    PathResolver primitivePath(primitivePathAttributes, _options.rootPath, _options.prefixAbsolutePaths, roots.relativeBase);
    PathResolver volumePath(volumePathAttributes(primitivePathAttributes), _options.rootPath, _options.prefixAbsolutePaths, roots.relativeBase);
    const GeoAttribute* recorded = recordedFieldAttribute(d);
    VolumeSplitter splitter;

    // Partitions keyed by (path, kind, volume) in first-use order; an empty path means unpathed.
    std::map<std::tuple<SdfPath, int, std::size_t>, std::size_t> byKey;
    std::set<SdfPath> overridePaths;
    std::set<SdfPath> fromUsd;
    bool warnedBadUSDPath = false;
    const GeoAttribute* primitiveSource = usdSourceAttribute(d, eGeoAttribClassPrimitive);
    bool warnedNestedUSD = false;
    const GeoAttribute* instancerPathAttribute = d.findAttribute(eGeoAttribClassPrimitive, kGeoUsdInstancerPathAttr);
    if (instancerPathAttribute && (instancerPathAttribute->storage() != eGeoStorageString || instancerPathAttribute->tupleSize() != 1 || instancerPathAttribute->isArray())) {
        instancerPathAttribute = nullptr;
    }

    auto newPartition = [&](const SdfPath& path, GeoUsdPrimKindEnum kind) -> Partition& {
        auto p = std::make_unique<Partition>();
        p->kind = kind;
        p->requestedPath = path;
        _partitions.push_back(std::move(p));

        return *_partitions.back();
    };
    // Subdivision meshes are keyed apart from polygon meshes, so a path holding both splits.
    const int subdivisionKey = 0x100;
    auto partitionFor = [&](const SdfPath& path, GeoUsdPrimKindEnum kind, bool subdivision = false, std::size_t volume = 0) -> Partition& {
        const auto key = std::make_tuple(path, int(kind) | (subdivision ? subdivisionKey : 0), volume);
        const auto it = byKey.find(key);
        if (it != byKey.end()) {
            return *_partitions[it->second];
        }
        byKey.emplace(key, _partitions.size());
        Partition& created = newPartition(path, kind);
        created.subdivision = subdivision;
        created.volume = volume;

        return created;
    };
    std::vector<const GeoElementGroup*> subdivisionGroups;
    if (_options.polygonsAsSubdivision && !_options.subdivisionGroup.empty()) {
        for (const std::string& g : d.groupNames(eGeoAttribClassPrimitive)) {
            if (geoNameMatchesPattern(_options.subdivisionGroup, g)) {
                subdivisionGroups.push_back(d.findGroup(eGeoAttribClassPrimitive, g));
            }
        }
    }
    const auto subdivides = [&](GeoOffset off) {
        if (!_options.polygonsAsSubdivision) {
            return false;
        }
        if (_options.subdivisionGroup.empty()) {
            return true;
        }
        for (const GeoElementGroup* group : subdivisionGroups) {
            if (group && group->contains(off)) {
                return true;
            }
        }

        return false;
    };

    forEachLive(d.primitiveMap(), [&](GeoOffset off) {
        const GeoPrimitiveTypeEnum type = d.primitiveType(off);
        if (type == eGeoPrimitivePackedUSD) {
            if (_options.packedUsdPrimitives == eGeoUsdPackedUsdIgnore) {
                return;
            }
            const SdfPath source(std::string(geoPackedUSDPath(d, off)));
            if (source.IsEmpty() || !source.IsAbsolutePath() || !source.IsPrimPath()) {
                if (!warnedBadUSDPath) {
                    _warnings.push_back("A packed USD primitive has no valid source path; it is not exported");
                    warnedBadUSDPath = true;
                }

                return;
            }
            // An over of an input prim has no place inside a prototype.
            if (nested) {
                if (!warnedNestedUSD) {
                    _warnings.push_back("A packed USD primitive inside packed geometry is not exported");
                    warnedNestedUSD = true;
                }

                return;
            }
            if (!overridePaths.insert(source).second) {
                _warnings.push_back("Several packed USD primitives override " + source.GetString() + "; the first one is kept");

                return;
            }
            Partition& p = partitionFor(source, eGeoUsdPrimOverride);
            p.primitives.push_back(std::size_t(off));

            return;
        }
        GeoUsdPrimKindEnum kind = eGeoUsdPrimMesh;
        if (type == eGeoPrimitivePolyline) {
            kind = eGeoUsdPrimCurves;
        } else if (type == eGeoPrimitiveBezierCurve) {
            kind = GeoBezierCurve(d, off).closed() ? eGeoUsdPrimBezierCurvesClosed : eGeoUsdPrimBezierCurves;
        } else if (type == eGeoPrimitivePackedGeometry) {
            switch (_options.packedMode) {
            case eGeoUsdPackedNativeInstances:
                kind = eGeoUsdPrimNativeInstances;
                break;
            case eGeoUsdPackedCreateXforms:
                kind = eGeoUsdPrimXform;
                break;
            case eGeoUsdPackedPointInstancer:
            case eGeoUsdPackedUnpack:
                kind = eGeoUsdPrimInstancer;
                break;
            }
        } else if (type == eGeoPrimitiveVDB) {
            kind = eGeoUsdPrimVolume;
        }
        PathResolver& resolver = (kind == eGeoUsdPrimVolume) ? volumePath : primitivePath;
        SdfPath path = resolver.empty() ? SdfPath() : resolver(off);
        if (type == eGeoPrimitivePackedGeometry && instancerPathAttribute) {
            const std::string_view value = instancerPathAttribute->getString(std::size_t(off));
            const bool relative = !value.empty() && (value.front() != '/') && !roots.relativeBase.IsEmpty();
            const SdfPath routed = resolvePathValue(value, relative ? roots.relativeBase : _options.rootPath, _options.prefixAbsolutePaths);
            if (!routed.IsEmpty()) {
                path = routed;
            }
        }
        if (namesSource(primitiveSource, std::size_t(off), path)) {
            fromUsd.insert(path);
        }
        const std::size_t volume = kind == eGeoUsdPrimVolume ? splitter.place(path, volumeFieldToken(d, recorded, off)) : 0;
        // Each packed primitive is an Xform of its own, carrying its transform.
        Partition& p = (kind == eGeoUsdPrimXform) ? newPartition(path, kind) : partitionFor(path, kind, kind == eGeoUsdPrimMesh && subdivides(off), volume);
        p.primitives.push_back(std::size_t(off));
    });

    {
        std::vector<char> used(d.elementOffsetSize(eGeoAttribClassPoint), 0);
        forEachLive(d.vertexMap(), [&](GeoOffset v) {
            const GeoOffset p = d.vertexPoint(v);
            if (p >= 0 && std::size_t(p) < used.size()) {
                used[std::size_t(p)] = 1;
            }
        });
        PathResolver pointPath(pathAttributes(d, eGeoAttribClassPoint, _options.pathAttributes, nullptr), _options.rootPath, _options.prefixAbsolutePaths, roots.relativeBase);
        const GeoAttribute* pointSource = usdSourceAttribute(d, eGeoAttribClassPoint);
        const GeoAttribute* pointType = d.findAttribute(eGeoAttribClassPoint, kGeoUsdPrimTypeAttr);
        if (pointType && (pointType->storage() != eGeoStorageString || pointType->tupleSize() != 1 || pointType->isArray())) {
            pointType = nullptr;
        }
        forEachLive(d.pointMap(), [&](GeoOffset p) {
            if (used[std::size_t(p)]) {
                return;
            }
            const SdfPath path = pointPath.empty() ? SdfPath() : pointPath(p);
            if (namesSource(pointSource, std::size_t(p), path)) {
                fromUsd.insert(path);
            }
            if (pointType && !path.IsEmpty()) {
                const std::string_view typeName = pointType->getString(std::size_t(p));
                if (!typeName.empty()) {
                    Partition& typed = newPartition(path, eGeoUsdPrimTyped);
                    typed.primType = TfToken(std::string(typeName));
                    typed.points.push_back(std::size_t(p));

                    return;
                }
            }
            partitionFor(path, eGeoUsdPrimPoints).points.push_back(std::size_t(p));
        });
    }

    const auto isGprim = [](GeoUsdPrimKindEnum kind) {
        return kind == eGeoUsdPrimMesh || isCurveKind(kind) || kind == eGeoUsdPrimPoints || kind == eGeoUsdPrimVolume;
    };
    const auto overlaid = [&](GeoUsdPrimKindEnum kind) {
        return kind == eGeoUsdPrimOverride || (isGprim(kind) && _options.otherPrimitives != eGeoUsdOtherDefine);
    };
    for (const auto& p : _partitions) {
        if ((p->kind == eGeoUsdPrimOverride) || p->requestedPath.IsEmpty()) {
            continue;
        }
        p->readFromUsd = fromUsd.count(p->requestedPath) != 0;
        // An over brings back nothing by itself, so overlaid geometry stays on its path.
        if (overlaid(p->kind)) {
            continue;
        }
        GeoUsdPlacementEnum placement = eGeoUsdPlacedAsRequested;
        const SdfPath placed = geoUsdPlacedPath(p->requestedPath, _options.rootPath, _options.inputScene.get(), p->readFromUsd, &placement);
        if (placement == eGeoUsdPlacedSourceGone) {
            _warnings.push_back(p->requestedPath.GetString() + " is not in the input scene; it goes under " + _options.rootPath.GetString());
        }
        p->requestedPath = placed;
    }

    std::map<SdfPath, int> perPath;
    for (const auto& p : _partitions) {
        if (!p->requestedPath.IsEmpty()) {
            perPath[p->requestedPath] += 1;
        }
    }
    // Shear is checked before naming, so an unpathed sheared partition is named for its new kind.
    std::vector<const Partition*> sheared;
    for (const auto& p : _partitions) {
        if (p->kind != eGeoUsdPrimInstancer) {
            continue;
        }
        // An unpathed or suffixed prim is never on the input, so it shares the frame of its parent.
        SdfPath framePath = _options.rootPath;
        if (!p->requestedPath.IsEmpty()) {
            framePath = perPath[p->requestedPath] > 1 ? p->requestedPath.GetParentPath() : p->requestedPath;
        }
        const GfMatrix4d frame = adjustedFrame(framePath);
        GfMatrix4d detailToWorld(1.);
        if (placesUnsourced()) {
            roots.frameFor(framePath, &detailToWorld);
        }
        for (std::size_t off : p->primitives) {
            if (shears(relativeTo(geoUsdMatrix(geoPackedTransform(d, GeoOffset(off))) * detailToWorld, frame))) {
                p->kind = eGeoUsdPrimNativeInstances;
                sheared.push_back(p.get());
                break;
            }
        }
    }

    // Final prim paths: unpathed partitions get <root>/<kind>_0; a path several partitions ask
    // for (incompatible types, several Xforms, or a packed USD override) gives each partition but
    // the override a sibling <name>_0, <name>_1 in first-use order. The volumes of one path, split
    // where a field name repeats, are such partitions too.
    std::map<SdfPath, std::size_t> volumesPerPath;
    for (const auto& p : _partitions) {
        if (p->kind == eGeoUsdPrimVolume) {
            volumesPerPath[p->requestedPath] += 1;
        }
    }
    std::set<SdfPath> taken;
    for (const auto& p : _partitions) {
        if ((p->kind == eGeoUsdPrimOverride) || (!p->requestedPath.IsEmpty() && perPath[p->requestedPath] == 1)) {
            taken.insert(p->requestedPath);
        }
    }
    std::map<SdfPath, std::set<int>> kindsPerPath;
    for (const auto& p : _partitions) {
        if (!p->requestedPath.IsEmpty()) {
            kindsPerPath[p->requestedPath].insert(int(p->kind) | (p->subdivision ? subdivisionKey : 0));
        }
    }
    const auto sharedPathWarning = [&](const std::set<int>& kinds) -> const char* {
        bool onlyXforms = true;
        bool onlyMeshes = true;
        for (int kind : kinds) {
            onlyXforms = onlyXforms && kind == int(eGeoUsdPrimXform);
            onlyMeshes = onlyMeshes && (kind & ~subdivisionKey) == int(eGeoUsdPrimMesh);
        }
        if (kinds.size() == 1 && onlyXforms) {
            return "Several packed primitives share the path ";
        }
        if (onlyMeshes) {
            return "Polygons and subdivision surfaces share the path ";
        }

        return "Several prims of incompatible types share the path ";
    };
    std::map<SdfPath, int> nextSuffix;
    std::map<int, int> nextUnpathed;
    for (const auto& p : _partitions) {
        if ((p->kind == eGeoUsdPrimOverride) || (!p->requestedPath.IsEmpty() && perPath[p->requestedPath] == 1)) {
            p->path = p->requestedPath;
            continue;
        }
        if ((p->kind == eGeoUsdPrimVolume) && (p->volume == 0) && (volumesPerPath[p->requestedPath] > 1)) {
            const SdfPath& at = p->requestedPath.IsEmpty() ? _options.rootPath : p->requestedPath;
            _volumeNotes.push_back("The grids at " + at.GetString() + " repeat field names, so they make " + std::to_string(volumesPerPath[p->requestedPath]) + " volumes");
        }
        SdfPath parent;
        std::string stem;
        int* next = nullptr;
        if (p->requestedPath.IsEmpty()) {
            parent = _options.rootPath;
            stem = kindName(p->kind);
            next = &nextUnpathed[int(p->kind)];
        } else {
            parent = p->requestedPath.GetParentPath();
            stem = p->requestedPath.GetName();
            const auto inserted = nextSuffix.emplace(p->requestedPath, 0);
            const std::set<int>& kinds = kindsPerPath[p->requestedPath];
            // Volumes alone at a path were split by their field names, which the volume note tells.
            if (inserted.second && (kinds != std::set<int> { int(eGeoUsdPrimVolume) })) {
                _warnings.push_back(sharedPathWarning(kinds) + p->requestedPath.GetString() + "; each becomes a sibling suffixed _0, _1, and so on");
            }
            next = &inserted.first->second;
        }
        for (;; ++*next) {
            const SdfPath candidate = parent.AppendChild(TfToken(stem + "_" + std::to_string(*next)));
            const bool onStage = _options.inputScene && _options.inputScene->holds(candidate);
            if (!perPath.count(candidate) && !onStage && taken.insert(candidate).second) {
                p->path = candidate;
                ++*next;
                break;
            }
        }
    }

    for (const Partition* p : sheared) {
        _shearedInstances.push_back(p->path);
        _warnings.push_back("Packed geometry at " + p->path.GetString() + " is sheared, which a point instancer cannot hold; it is written as native instances");
    }
    const GeoAttribute* pointSource = usdSourceAttribute(d, eGeoAttribClassPoint);
    const auto namesItsSource = [&](const Partition& p) {
        const std::string& path = p.path.GetString();
        for (std::size_t off : p.primitives) {
            if (primitiveSource && primitiveSource->getString(off) == path) {
                return true;
            }
        }
        for (std::size_t off : p.points) {
            if (pointSource && pointSource->getString(off) == path) {
                return true;
            }
        }

        return false;
    };
    for (const auto& p : _partitions) {
        const GeoUsdInputPrim* input = inputPrim(p->path);
        p->onInput = input != nullptr;
        if (p->kind == eGeoUsdPrimOverride) {
            p->overlay = true;
            continue;
        }
        p->sameTypeOnInput = input && input->typeName == (p->kind == eGeoUsdPrimTyped ? p->primType : kindTypeName(p->kind));
        p->namesSource = namesItsSource(*p);
        // Without an input scene, the prim the geometry was read from is taken to be in the scene
        // the result is composed over.
        const bool sourceHeld = p->onInput || (!nested && editsInPlace() && !_options.inputScene);
        p->editsSource = (_options.mode == eGeoUsdModeEditSourcePrims) && sourceHeld && isGprim(p->kind) && p->namesSource;
        p->overlay = p->editsSource || overlaid(p->kind);
        p->transformOnly = p->overlay && !p->editsSource && (_options.otherPrimitives == eGeoUsdOtherOverlayTransforms);
        if (p->overlay && !p->onInput && !(p->editsSource && !_options.inputScene)) {
            _overlaysWithoutPrim.push_back(p->path);
        }
    }

    for (const auto& p : _partitions) {
        if (p->kind == eGeoUsdPrimOverride) {
            continue;
        }
        p->world = placesOwnSource(*p) ? sourceWorld(*p) : frameOf(p->path);
        GfMatrix4d detailToWorld(1.);
        p->frameRoot = roots.frameFor(p->path, &detailToWorld);
        if (placesUnsourced()) {
            p->detailToWorld = detailToWorld;
            p->unsourcedToPrim = relativeTo(detailToWorld, p->world);
        }
        // Written as it is, geometry without a source has no frame to report.
        if (nested || editsInPlace()) {
            continue;
        }
        bool unsourced = false;
        for (std::size_t off : p->primitives) {
            if (!primitiveSource || (primitiveSource->get<std::int32_t>(off) <= 0)) {
                unsourced = true;
                break;
            }
        }
        for (std::size_t k = 0; !unsourced && (k < p->points.size()); ++k) {
            unsourced = !pointSource || (pointSource->get<std::int32_t>(p->points[k]) <= 0);
        }
        if (unsourced) {
            _placements.emplace_back(p->path, p->frameRoot);
        }
    }

    {
        bool warnedVertexGroups = false;
        if (!d.groupNames(eGeoAttribClassVertex).empty()) {
            _warnings.push_back("Vertex groups have no USD equivalent and are not exported");
            warnedVertexGroups = true;
        }
        if (!d.edgeGroupNames().empty()) {
            _warnings.push_back("Edge groups have no USD equivalent and are not exported");
        }
        (void)warnedVertexGroups;
    }

    if (!nested) {
        // An over root keeps a fully overlaid conversion from defining anything the input lacks.
        bool underRoot = false;
        bool definedUnderRoot = false;
        for (const auto& p : _partitions) {
            if (p->path.HasPrefix(_options.rootPath)) {
                underRoot = true;
                definedUnderRoot = definedUnderRoot || !p->overlay;
            }
        }
        if (underRoot) {
            ensurePrim(_options.rootPath, definedUnderRoot ? parentSpecifier(SdfSpecifierDef, _options.rootPath) : SdfSpecifierOver, TfToken());
        }
    }

    // A prototype or an Xform's contents are self-contained: every path stays under its root.
    const auto nestedOptions = [&](const SdfPath& root) {
        GeoUsdConvertOptions sub = _options;
        sub.inputScene.reset();
        sub.prototypeViewportLod.clear();
        sub.rootPath = root;
        sub.prefixAbsolutePaths = true;
        sub.otherPrimitives = eGeoUsdOtherDefine;
        sub.defineOnlyLeafPrimitives = false;
        sub.kindAuthoring = eGeoUsdKindNone;

        return sub;
    };
    std::set<SdfPath> prototypeContainers;
    for (std::size_t i = 0; i < _partitions.size(); ++i) {
        Partition& p = *_partitions[i];
        if (p.kind == eGeoUsdPrimInstancer || p.kind == eGeoUsdPrimNativeInstances) {
            p.prototypesPath = p.path.AppendChild(tk.prototypes);
            const GeoAttribute* routed = d.findAttribute(eGeoAttribClassPrimitive, kGeoUsdPrototypesPathAttr);
            if (routed && routed->storage() == eGeoStorageString && routed->tupleSize() == 1 && !routed->isArray()) {
                std::string first;
                bool differs = false;
                for (std::size_t off : p.primitives) {
                    const std::string text(routed->getString(off));
                    if (text.empty()) {
                        continue;
                    }
                    if (first.empty()) {
                        first = text;
                    } else if (text != first) {
                        differs = true;
                    }
                }
                if (differs) {
                    _warnings.push_back("The prim " + p.path.GetString() + " holds several values of " + kGeoUsdPrototypesPathAttr + "; the first, " + first + ", is used");
                }
                if (!first.empty()) {
                    const SdfPath container = resolvePathValue(first, _options.rootPath, _options.prefixAbsolutePaths);
                    if (container.IsEmpty() || container == p.path || p.path.HasPrefix(container)) {
                        _warnings.push_back("The prototypes path " + first + " cannot hold the prototypes of " + p.path.GetString() + "; they go beneath it");
                    } else {
                        p.prototypesPath = container;
                    }
                }
            }
            if (!prototypeContainers.insert(p.prototypesPath).second) {
                _warnings.push_back("The prototypes path " + p.prototypesPath.GetString() + " is already used by another prim; the prototypes of " + p.path.GetString() + " go beneath it");
                p.prototypesPath = p.path.AppendChild(tk.prototypes);
                prototypeContainers.insert(p.prototypesPath);
            }
            std::map<const GeoDetail*, std::int32_t> index;
            p.instancePrototype.reserve(p.primitives.size());
            for (std::size_t off : p.primitives) {
                const GeoDetailConstPtr contained = geoPackedDetail(d, GeoOffset(off));
                auto it = index.find(contained.get());
                if (it == index.end()) {
                    it = index.emplace(contained.get(), std::int32_t(p.prototypeDetails.size())).first;
                    p.prototypeDetails.push_back(contained);
                }
                p.instancePrototype.push_back(it->second);
            }
            const GeoAttribute* lod = p.kind == eGeoUsdPrimInstancer ? viewportLodAttribute(d) : nullptr;
            for (std::size_t k = 0; k < p.prototypeDetails.size(); ++k) {
                GeoUsdConvertOptions sub = nestedOptions(p.prototypesPath.AppendChild(TfToken("proto_" + std::to_string(k))));
                if (lod) {
                    const auto first = std::find(p.instancePrototype.begin(), p.instancePrototype.end(), std::int32_t(k));
                    sub.prototypeViewportLod = std::string(lod->getString(p.primitives[std::size_t(first - p.instancePrototype.begin())]));
                }
                p.prototypes.push_back(std::shared_ptr<const GeoUsdConvert>(new GeoUsdConvert(p.prototypeDetails[k], sub, true)));
                const GeoUsdConvert& proto = *p.prototypes.back();
                _volumeNotes.insert(_volumeNotes.end(), proto._volumeNotes.begin(), proto._volumeNotes.end());
                _volumeWriteFailures.insert(_volumeWriteFailures.end(), proto._volumeWriteFailures.begin(), proto._volumeWriteFailures.end());
            }
        } else if (p.kind == eGeoUsdPrimXform) {
            p.prototypeDetails.push_back(geoPackedDetail(d, GeoOffset(p.primitives.front())));
            p.prototypes.push_back(std::shared_ptr<const GeoUsdConvert>(new GeoUsdConvert(p.prototypeDetails.front(), nestedOptions(p.path), true)));
        }
        planProperties(p);
        planAttributeSubsets(p);
        trimInputOverrides(p);
        planRemovedAttributeBlocks(p);
        planMaterials(p);
        planPrimState(p);
        if (!geoNameMatchesPattern(_options.attributes, GeoDetail::kPositionName)) {
            p.properties.erase(std::remove_if(p.properties.begin(), p.properties.end(), [](const PropertyPlan& plan) { return plan.name == UsdGeomTokens->points || plan.name == UsdGeomTokens->extent; }), p.properties.end());
        }
        if (_options.topology == eGeoUsdTopologyNone) {
            p.properties.erase(std::remove_if(p.properties.begin(), p.properties.end(), [](const PropertyPlan& plan) { return isTopologyProperty(plan.name); }), p.properties.end());
        }
        addPartitionSpecs(i);
    }
    if (!readPrims.empty()) {
        deactivateRemoved(readPrims);
    }
    if (!nested) {
        authorKinds();
        const SdfPathVector prefixes = _options.rootPath.GetPrefixes();
        if (_options.setDefaultPrim && !prefixes.empty() && _specs.count(prefixes.front())) {
            _specs[_topPath].set(SdfFieldKeys->DefaultPrim, VtValue(prefixes.front().GetNameToken()));
        }
    }
    for (const std::unique_ptr<Partition>& p : _partitions) {
        for (const std::shared_ptr<const GeoUsdConvert>& proto : p->prototypes) {
            _matrixTransforms.insert(_matrixTransforms.end(), proto->_matrixTransforms.begin(), proto->_matrixTransforms.end());
        }
    }
    std::sort(_matrixTransforms.begin(), _matrixTransforms.end());
    _matrixTransforms.erase(std::unique(_matrixTransforms.begin(), _matrixTransforms.end()), _matrixTransforms.end());
    std::sort(_keptValues.begin(), _keptValues.end());
    _keptValues.erase(std::unique(_keptValues.begin(), _keptValues.end()), _keptValues.end());
    finishSpecs();
}

bool
GeoUsdConvert::forcedMatrix(const SdfPath& path) const
{
    return std::binary_search(_options.matrixTransforms.begin(), _options.matrixTransforms.end(), path);
}

bool
GeoUsdConvert::forcedValue(const SdfPath& primPath,
                           const TfToken& name) const
{
    return !_options.keptValues.empty() && std::binary_search(_options.keptValues.begin(), _options.keptValues.end(), primPath.AppendProperty(name));
}

bool
GeoUsdConvert::placesOwnSource(const Partition& p) const
{
    const bool gprim = (p.kind == eGeoUsdPrimMesh) || isCurveKind(p.kind) || (p.kind == eGeoUsdPrimPoints) || (p.kind == eGeoUsdPrimVolume);

    return _options.placeAtSource && (_options.mode == eGeoUsdModeCreatePrims) && !_options.inputScene && gprim && p.namesSource;
}

bool
GeoUsdConvert::editsInPlace() const
{
    return _options.placeAtSource && (_options.mode == eGeoUsdModeEditSourcePrims);
}

bool
GeoUsdConvert::placesUnsourced() const
{
    return _options.placeAtSource && _options.adjustTransformsForInputHierarchy && (_options.mode == eGeoUsdModeCreatePrims);
}

bool
GeoUsdConvert::inSourceScene(const SdfPath& path) const
{
    return _options.inputScene ? (inputPrim(path) != nullptr) : (_recordedPrims.count(path) != 0);
}

GfMatrix4d
GeoUsdConvert::sourceWorld(const Partition& p) const
{
    const GeoDetail& d = *_detail;
    for (const GeoAttribClassEnum cls : { eGeoAttribClassPrimitive, eGeoAttribClassPoint }) {
        const GeoAttribute* source = usdSourceAttribute(d, cls);
        for (std::size_t off : (cls == eGeoAttribClassPrimitive) ? p.primitives : p.points) {
            if (namesSource(source, off, p.path)) {
                return recordedMatrix(d, cls, kGeoUsdXformAttr, off) * recordedMatrix(d, cls, kGeoUsdRootXformAttr, off);
            }
        }
    }

    return GfMatrix4d(1.);
}

void
GeoUsdConvert::deactivateRemoved(const std::vector<std::string>& readPrims)
{
    const GeoDetail& d = *_detail;
    std::set<SdfPath> kept;
    for (const auto& p : _partitions) {
        if (p->namesSource || (p->kind == eGeoUsdPrimOverride)) {
            kept.insert(p->path);
        }
    }
    // A packed USD primitive left out of the export still holds its prim.
    forEachLive(d.primitiveMap(), [&](GeoOffset off) {
        if (d.primitiveType(off) == eGeoPrimitivePackedUSD) {
            const std::string_view path = geoPackedUSDPath(d, off);
            if (!path.empty() && SdfPath::IsValidPathString(std::string(path))) {
                kept.insert(SdfPath(std::string(path)));
            }
        }
    });
    std::set<SdfPath> listed;
    for (const std::string& text : readPrims) {
        if (SdfPath::IsValidPathString(text)) {
            const SdfPath path(text);
            if (path.IsAbsolutePath() && path.IsPrimPath()) {
                listed.insert(path);
            }
        }
    }
    for (const SdfPath& path : listed) {
        // Without an input scene, the read's own list says the prim is in the scene.
        if (kept.count(path) || !(inputPrim(path) || (editsInPlace() && !_options.inputScene))) {
            continue;
        }
        // Geometry written at or beneath the prim needs it active.
        bool holdsGeometry = false;
        for (const auto& p : _partitions) {
            if (p->path.HasPrefix(path)) {
                holdsGeometry = true;
                break;
            }
        }
        if (holdsGeometry) {
            continue;
        }
        ensurePrim(path, SdfSpecifierOver, TfToken()).set(SdfFieldKeys->Active, VtValue(false));
        _deactivated.push_back(path);
    }
}

std::vector<SdfPath>
geoUsdRangeKeptValues(const std::vector<const GeoUsdConvert*>& converts)
{
    std::vector<SdfPath> paths;
    for (const GeoUsdConvert* convert : converts) {
        if (convert) {
            paths.insert(paths.end(), convert->keptValues().begin(), convert->keptValues().end());
        }
    }
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());

    return paths;
}

std::vector<SdfPath>
geoUsdRangeMatrixTransforms(const std::vector<const GeoUsdConvert*>& converts)
{
    std::vector<SdfPath> paths;
    for (const GeoUsdConvert* convert : converts) {
        if (convert) {
            paths.insert(paths.end(), convert->matrixTransforms().begin(), convert->matrixTransforms().end());
        }
    }
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());

    return paths;
}

SdfSpecifier
GeoUsdConvert::parentSpecifier(SdfSpecifier childSpecifier,
                               const SdfPath& parent) const
{
    // An over's ancestors stay overs, so that an over brings nothing into the scene by itself.
    if ((childSpecifier != SdfSpecifierDef) || _options.defineOnlyLeafPrimitives) {
        return SdfSpecifierOver;
    }
    // Editing in place, the scene's own prims take its opinions, transforms and types included.
    if (editsInPlace() && inSourceScene(parent)) {
        return SdfSpecifierOver;
    }

    return SdfSpecifierDef;
}

GeoUsdConvert::SpecEntry&
GeoUsdConvert::ensurePrim(const SdfPath& path,
                          SdfSpecifier specifier,
                          const TfToken& typeName)
{
    // An intermediate prim the input holds keeps the input's type; one it lacks gets the parent type.
    const auto intermediateType = [&]() {
        return inputPrim(path) ? TfToken() : _options.parentPrimitiveType;
    };
    auto it = _specs.find(path);
    if (it != _specs.end()) {
        SpecEntry& e = it->second;
        if (e.type == SdfSpecTypePrim) {
            const VtValue* current = e.get(SdfFieldKeys->Specifier);
            // A partition's own prim keeps the specifier its mode gives it.
            if (specifier == SdfSpecifierDef && e.partition < 0 && current && current->Get<SdfSpecifier>() == SdfSpecifierOver) {
                e.set(SdfFieldKeys->Specifier, VtValue(SdfSpecifierDef));
                const TfToken type = intermediateType();
                if (typeName.IsEmpty() && !e.get(SdfFieldKeys->TypeName) && !type.IsEmpty()) {
                    e.set(SdfFieldKeys->TypeName, VtValue(type));
                }
                if (path != _topPath) {
                    ensurePrim(path.GetParentPath(), parentSpecifier(SdfSpecifierDef, path.GetParentPath()), TfToken());
                }
            }
            if (!typeName.IsEmpty()) {
                e.set(SdfFieldKeys->TypeName, VtValue(typeName));
            }
        }

        return e;
    }
    // Only a prototype's top prim lacks a parent spec; walking up from a path outside it would
    // never reach a spec and recurse without end. Such a spec would also sit outside the
    // prototype, where the copy into the parent convert could land it on one of the parent's own.
    if (!path.HasPrefix(_topPath)) {
        _warnings.push_back("The prim " + path.GetString() + " lies outside " + _topPath.GetString() + ", so it is not exported");

        return scratchSpec();
    }
    const SdfPath parent = path.GetParentPath();
    SpecEntry& parentEntry = ensurePrim(parent, parentSpecifier(specifier, parent), TfToken());
    parentEntry.primChildren.push_back(path.GetNameToken());

    SpecEntry e;
    e.type = SdfSpecTypePrim;
    e.set(SdfFieldKeys->Specifier, VtValue(specifier));
    if (!typeName.IsEmpty()) {
        e.set(SdfFieldKeys->TypeName, VtValue(typeName));
    } else if (specifier == SdfSpecifierDef) {
        const TfToken type = intermediateType();
        if (!type.IsEmpty()) {
            e.set(SdfFieldKeys->TypeName, VtValue(type));
        }
    }

    return _specs.emplace(path, std::move(e)).first->second;
}

void
GeoUsdConvert::authorKinds()
{
    if (_options.kindAuthoring == eGeoUsdKindNone) {
        return;
    }
    // The intermediate prims this conversion defines where the input lacks them.
    const auto created = [&](const SdfPath& path) -> SpecEntry* {
        const auto it = _specs.find(path);
        if (it == _specs.end() || it->second.type != SdfSpecTypePrim || it->second.partition >= 0 || it->second.prototype >= 0) {
            return nullptr;
        }
        const VtValue* specifier = it->second.get(SdfFieldKeys->Specifier);
        if (!specifier || specifier->Get<SdfSpecifier>() != SdfSpecifierDef || inputPrim(path)) {
            return nullptr;
        }

        return &it->second;
    };
    std::vector<SdfPath> paths;
    for (const auto& entry : _specs) {
        if (created(entry.first)) {
            paths.push_back(entry.first);
        }
    }
    const TfToken component("component");
    const TfToken group("group");
    const TfToken assembly("assembly");
    for (const SdfPath& path : paths) {
        SpecEntry& e = *created(path);
        const bool top = !created(path.GetParentPath());
        bool leaf = true;
        for (const TfToken& child : e.primChildren) {
            if (created(path.AppendChild(child))) {
                leaf = false;
                break;
            }
        }
        TfToken kind;
        switch (_options.kindAuthoring) {
        case eGeoUsdKindOneComponent:
            kind = top ? component : TfToken();
            break;
        case eGeoUsdKindNestedGroupsAndComponents:
            kind = leaf ? component : group;
            break;
        case eGeoUsdKindNestedAssemblyGroupsAndComponents:
            kind = leaf ? component : (top ? assembly : group);
            break;
        case eGeoUsdKindNone:
            break;
        }
        if (!kind.IsEmpty()) {
            e.set(SdfFieldKeys->Kind, VtValue(kind));
        }
    }
}

GeoUsdConvert::SpecEntry&
GeoUsdConvert::scratchSpec()
{
    _scratch = std::make_unique<SpecEntry>();

    return *_scratch;
}

GeoUsdConvert::SpecEntry&
GeoUsdConvert::addProperty(const SdfPath& primPath,
                           const PropertyPlan& plan)
{
    if (!primPath.HasPrefix(_topPath)) {
        return scratchSpec();
    }
    _specs[primPath].properties.push_back(plan.name);
    SpecEntry e;
    if (plan.relationship) {
        e.type = SdfSpecTypeRelationship;
        e.set(SdfFieldKeys->Custom, VtValue(false));
        e.set(SdfFieldKeys->Variability, VtValue(plan.variability));
        e.set(SdfFieldKeys->TargetPaths, VtValue(SdfPathListOp::CreateExplicit(plan.targets)));
    } else {
        e.type = SdfSpecTypeAttribute;
        e.set(SdfFieldKeys->TypeName, VtValue(plan.typeName.GetAsToken()));
        e.set(SdfFieldKeys->Custom, VtValue(plan.custom));
        e.set(SdfFieldKeys->Variability, VtValue(plan.variability));
        if (!plan.interpolation.IsEmpty()) {
            e.set(UsdGeomTokens->interpolation, VtValue(plan.interpolation));
        }
        if (plan.elementSize > 1) {
            e.set(UsdGeomTokens->elementSize, VtValue(plan.elementSize));
        }
        if (plan.dictJson) {
            e.set(SdfFieldKeys->CustomData, VtValue(dictPrimvarCustomData()));
        }
        if (plan.source == eGeoUsdSourceStatic) {
            e.set(SdfFieldKeys->Default, plan.staticDefault);
        } else {
            e.lazyDefault = true;
        }
        e.defaultOnly = plan.defaultOnly;
    }

    return _specs.emplace(primPath.AppendProperty(plan.name), std::move(e)).first->second;
}

void
GeoUsdConvert::planProperties(Partition& p)
{
    const GeoDetail& d = *_detail;
    const auto& n = SdfValueTypeNames;
    std::set<TfToken> used;

    auto builtin = [&](const TfToken& name, const SdfValueTypeName& type) {
        PropertyPlan plan;
        plan.name = name;
        plan.typeName = type;
        used.insert(name);
        p.properties.push_back(std::move(plan));
    };
    auto uniformToken = [&](const TfToken& name, const TfToken& value) {
        PropertyPlan plan;
        plan.name = name;
        plan.typeName = n->Token;
        plan.variability = SdfVariabilityUniform;
        plan.source = eGeoUsdSourceStatic;
        plan.staticDefault = VtValue(value);
        used.insert(name);
        p.properties.push_back(std::move(plan));
    };

    // The prim's ops replace the input's op order, which would otherwise lose its reset.
    auto transformPlans = [&]() {
        const Tokens& tk = tokens();
        // A prim carrying its source's whole world transform gets it as the one matrix it was read as.
        const bool matrixOnly = placesOwnSource(p);
        p.commonTransform = !matrixOnly && _options.useXformCommonAPI && !forcedMatrix(p.path) && !shears(ownTransform(p));
        if (!matrixOnly && _options.useXformCommonAPI && !p.commonTransform) {
            _warnings.push_back("The transform of " + p.path.GetString() + " shears on at least one frame, which XformCommonAPI cannot hold; it is written as a matrix");
            _matrixTransforms.push_back(p.path);
        }
        VtTokenArray ops;
        const GeoUsdInputPrim* input = inputPrim(p.path);
        if (input && input->resetsXformStack) {
            ops.push_back(UsdGeomXformOpTypes->resetXformStack);
        }
        if (p.commonTransform) {
            builtin(tk.xformOpTranslate, n->Double3);
            builtin(tk.xformOpRotateXYZ, n->Float3);
            builtin(tk.xformOpScale, n->Float3);
            ops.push_back(tk.xformOpTranslate);
            ops.push_back(tk.xformOpRotateXYZ);
            ops.push_back(tk.xformOpScale);
        } else {
            builtin(tk.xformOpTransform, n->Matrix4d);
            ops.push_back(tk.xformOpTransform);
        }
        PropertyPlan order;
        order.name = UsdGeomTokens->xformOpOrder;
        order.typeName = n->TokenArray;
        order.variability = SdfVariabilityUniform;
        order.source = eGeoUsdSourceStatic;
        order.staticDefault = VtValue(ops);
        used.insert(order.name);
        p.properties.push_back(std::move(order));
    };
    if (p.transformOnly) {
        transformPlans();

        return;
    }
    if (placesOwnSource(p)) {
        transformPlans();
    }

    std::vector<std::pair<GeoAttribClassEnum, TfToken>> classes;
    bool attributesOnly = false;
    switch (p.kind) {
    case eGeoUsdPrimMesh:
        builtin(UsdGeomTokens->points, n->Point3fArray);
        builtin(UsdGeomTokens->faceVertexCounts, n->IntArray);
        builtin(UsdGeomTokens->faceVertexIndices, n->IntArray);
        builtin(UsdGeomTokens->extent, n->Float3Array);
        uniformToken(UsdGeomTokens->subdivisionScheme, p.subdivision ? UsdGeomTokens->catmullClark : UsdGeomTokens->none);
        if (_options.reversePolygons) {
            uniformToken(UsdGeomTokens->orientation, UsdGeomTokens->leftHanded);
        }
        // Finest first: when a name is on several classes, the one a renderer would read wins.
        classes = { { eGeoAttribClassVertex, UsdGeomTokens->faceVarying },
                    { eGeoAttribClassPoint, UsdGeomTokens->vertex },
                    { eGeoAttribClassPrimitive, UsdGeomTokens->uniform },
                    { eGeoAttribClassDetail, UsdGeomTokens->constant } };
        break;
    case eGeoUsdPrimCurves:
    case eGeoUsdPrimBezierCurves:
    case eGeoUsdPrimBezierCurvesClosed:
        builtin(UsdGeomTokens->points, n->Point3fArray);
        builtin(UsdGeomTokens->curveVertexCounts, n->IntArray);
        builtin(UsdGeomTokens->extent, n->Float3Array);
        if (isBezierKind(p.kind)) {
            uniformToken(UsdGeomTokens->type, UsdGeomTokens->cubic);
            uniformToken(UsdGeomTokens->basis, UsdGeomTokens->bezier);
        } else {
            uniformToken(UsdGeomTokens->type, UsdGeomTokens->linear);
        }
        uniformToken(UsdGeomTokens->wrap, p.kind == eGeoUsdPrimBezierCurvesClosed ? UsdGeomTokens->periodic : UsdGeomTokens->nonperiodic);
        classes = { { eGeoAttribClassVertex, UsdGeomTokens->vertex },
                    { eGeoAttribClassPoint, UsdGeomTokens->vertex },
                    { eGeoAttribClassPrimitive, UsdGeomTokens->uniform },
                    { eGeoAttribClassDetail, UsdGeomTokens->constant } };
        break;
    case eGeoUsdPrimPoints:
        builtin(UsdGeomTokens->points, n->Point3fArray);
        builtin(UsdGeomTokens->extent, n->Float3Array);
        classes = { { eGeoAttribClassPoint, UsdGeomTokens->vertex },
                    { eGeoAttribClassDetail, UsdGeomTokens->constant } };
        break;
    case eGeoUsdPrimInstancer: {
        builtin(UsdGeomTokens->protoIndices, n->IntArray);
        builtin(UsdGeomTokens->positions, n->Point3fArray);
        builtin(UsdGeomTokens->orientations, n->QuathArray);
        builtin(UsdGeomTokens->scales, n->Float3Array);
        PropertyPlan rel;
        rel.name = UsdGeomTokens->prototypes;
        rel.relationship = true;
        for (const auto& proto : p.prototypes) {
            rel.targets.push_back(proto->_options.rootPath);
        }
        p.properties.push_back(std::move(rel));

        return;
    }
    case eGeoUsdPrimNativeInstances:
        return;
    case eGeoUsdPrimOverride: {
        const GeoUsdInputPrim* input = inputPrim(p.path);
        p.unmoved = input && !forcedValue(p.path, UsdGeomTokens->xformOpOrder) && sameTransform(ownTransform(p), relativeTo(input->world, input->parentWorld));
        if (!p.unmoved) {
            transformPlans();
            _keptValues.push_back(p.path.AppendProperty(UsdGeomTokens->xformOpOrder));
        }
        if (_options.packedUsdPrimitives != eGeoUsdPackedUsdOverlayTransformsAndAttributes) {
            return;
        }
        // A packed USD primitive is one element; its point is the one its vertex uses.
        classes = { { eGeoAttribClassPrimitive, UsdGeomTokens->constant },
                    { eGeoAttribClassPoint, UsdGeomTokens->constant } };
        attributesOnly = true;
        break;
    }
    case eGeoUsdPrimXform:
    case eGeoUsdPrimTyped:
        transformPlans();

        return;
    case eGeoUsdPrimVolume: {
        builtin(UsdGeomTokens->extent, n->Float3Array);
        const GeoUsdInputPrim* input = inputPrim(p.path);
        const std::string directory = volumeDirectoryOf(_options);
        const GeoAttribute* recorded = recordedFieldAttribute(d);
        std::set<TfToken> taken;
        std::set<SdfPath> takenPrims;
        p.fields.assign(p.primitives.size(), TfToken());
        p.fieldPrims.assign(p.primitives.size(), SdfPath());
        // Grids read through one of the input volume's fields take that field back first, so a
        // grid named like another of its fields cannot take it from them.
        if (input && recorded) {
            for (std::size_t i = 0; i < p.primitives.size(); ++i) {
                const TfToken name(std::string(recorded->getString(p.primitives[i])));
                if (name.IsEmpty() || taken.count(name)) {
                    continue;
                }
                for (const auto& [inputName, target] : input->fields) {
                    if (inputName != name) {
                        continue;
                    }
                    // A field prim elsewhere may be shared by other volumes, which must keep it.
                    const SdfPath prim = (target.GetParentPath() == p.path && !takenPrims.count(target)) ? target : SdfPath();
                    if (!prim.IsEmpty()) {
                        taken.insert(name);
                        takenPrims.insert(prim);
                        p.fields[i] = name;
                        p.fieldPrims[i] = prim;
                    }
                    break;
                }
            }
        }
        for (std::size_t i = 0; i < p.primitives.size(); ++i) {
            if (!p.fields[i].IsEmpty()) {
                continue;
            }
            const TfToken base = volumeFieldToken(d, recorded, GeoOffset(p.primitives[i]));
            TfToken field = base;
            for (int k = 1; taken.count(field) || takenPrims.count(p.path.AppendChild(field)); ++k) {
                field = TfToken(base.GetString() + "_" + std::to_string(k));
            }
            taken.insert(field);
            takenPrims.insert(p.path.AppendChild(field));
            if (field != base) {
                _volumeNotes.push_back("The prim " + p.path.AppendChild(base).GetString() + " holds another field of the input, so the grid " + std::string(geoVDBName(d, GeoOffset(p.primitives[i]))) + " is the field " + field.GetString());
            }
            p.fields[i] = field;
            p.fieldPrims[i] = p.path.AppendChild(field);
        }
        std::map<std::string, int> sameNamed;
        p.fieldIndices.reserve(p.primitives.size());
        for (std::size_t i = 0; i < p.primitives.size(); ++i) {
            p.fieldIndices.push_back(sameNamed[volumeStoredName(d, recorded, GeoOffset(p.primitives[i]))]++);
            PropertyPlan rel;
            rel.name = TfToken("field:" + p.fields[i].GetString());
            rel.relationship = true;
            rel.targets = { p.fieldPrims[i] };
            p.properties.push_back(std::move(rel));
        }
        p.volumeGrids.reserve(p.primitives.size());
        for (std::size_t off : p.primitives) {
            p.volumeGrids.push_back(volumeGridInPrimSpace(d, off, toPrimSpace(p, eGeoAttribClassPrimitive, off)));
        }
        std::string error;
        if (!ensureVolumeFile(d, p.primitives, p.volumeGrids, recorded, directory, &p.volumeFile, &error, _options.aborted)) {
            if (_options.aborted && _options.aborted()) {
                _volumeWriteFailures.push_back("The grids of the volume " + p.path.GetString() + " were not written, so its fields have no file: the render was aborted");
            } else {
                _volumeWriteFailures.push_back("The grids of the volume " + p.path.GetString() + " could not be written, so its fields have no file: " + error);
            }
            p.volumeFile.clear();
        }
        // The input's other OpenVDB fields are blocked: the detail's grids replace them.
        if (input) {
            for (const auto& [inputName, target] : input->fields) {
                if (taken.count(inputName)) {
                    continue;
                }
                PropertyPlan rel;
                rel.name = TfToken("field:" + inputName.GetString());
                rel.relationship = true;
                p.properties.push_back(std::move(rel));
            }
        }

        return;
    }
    }

    // The offsets of the attribute class's elements behind the partition, as buildValues() reads them.
    const auto elementsOfClass = [&](GeoAttribClassEnum cls) {
        std::vector<std::size_t> out;
        if (cls == eGeoAttribClassDetail) {
            out.push_back(0);
        } else if (cls == eGeoAttribClassPrimitive) {
            out = p.primitives;
        } else if (cls == eGeoAttribClassPoint && p.kind == eGeoUsdPrimPoints) {
            out = p.points;
        } else {
            for (std::size_t off : p.primitives) {
                const GeoVertexRange r = d.primitiveVertices(GeoOffset(off));
                for (GeoOffset v = r.start; v < r.start + r.count; ++v) {
                    out.push_back(cls == eGeoAttribClassVertex ? std::size_t(v) : std::size_t(d.vertexPoint(v)));
                }
            }
        }

        return out;
    };
    const auto coarserInputClass = [&](const TfToken& inputInterpolation, GeoAttribClassEnum cls) -> std::optional<GeoAttribClassEnum> {
        const bool curves = isCurveKind(p.kind);
        // Curves have one USD point per vertex, so their point and vertex classes are as fine.
        const auto rank = [&](GeoAttribClassEnum c) {
            switch (c) {
            case eGeoAttribClassDetail:
                return 0;
            case eGeoAttribClassPrimitive:
                return 1;
            case eGeoAttribClassPoint:
                return 2;
            case eGeoAttribClassVertex:
                return curves ? 2 : 3;
            }

            return 0;
        };
        std::optional<GeoAttribClassEnum> from;
        if (inputInterpolation == UsdGeomTokens->constant) {
            from = eGeoAttribClassDetail;
        } else if ((inputInterpolation == UsdGeomTokens->uniform) && (p.kind == eGeoUsdPrimMesh || curves)) {
            from = eGeoAttribClassPrimitive;
        } else if ((inputInterpolation == UsdGeomTokens->vertex || inputInterpolation == UsdGeomTokens->varying) && (p.kind == eGeoUsdPrimMesh || p.kind == eGeoUsdPrimPoints)) {
            from = eGeoAttribClassPoint;
        }
        if (!from || (rank(*from) >= rank(cls))) {
            return std::nullopt;
        }

        return from;
    };
    const auto groupsOfClass = [&](GeoAttribClassEnum coarse, GeoAttribClassEnum cls) {
        std::vector<std::vector<std::size_t>> groups;
        if (coarse == eGeoAttribClassDetail) {
            groups.push_back(elementsOfClass(cls));

            return groups;
        }
        std::unordered_map<std::size_t, std::size_t> groupOfPoint;
        for (std::size_t off : p.primitives) {
            const GeoVertexRange r = d.primitiveVertices(GeoOffset(off));
            if (coarse == eGeoAttribClassPrimitive) {
                groups.emplace_back();
            }
            for (GeoOffset v = r.start; v < r.start + r.count; ++v) {
                const std::size_t element = cls == eGeoAttribClassVertex ? std::size_t(v) : std::size_t(d.vertexPoint(v));
                if (coarse == eGeoAttribClassPrimitive) {
                    groups.back().push_back(element);
                    continue;
                }
                const auto inserted = groupOfPoint.emplace(std::size_t(d.vertexPoint(v)), groups.size());
                if (inserted.second) {
                    groups.emplace_back();
                }
                groups[inserted.first->second].push_back(element);
            }
        }
        // A primitive without vertices has no value to keep.
        for (const std::vector<std::size_t>& g : groups) {
            if (g.empty()) {
                groups.clear();
                break;
            }
        }

        return groups;
    };
    const bool widthsAllowed = isCurveKind(p.kind) || p.kind == eGeoUsdPrimPoints;
    for (const auto& [cls, interpolation] : classes) {
        for (std::size_t i = 0; i < d.attributeCount(cls); ++i) {
            const GeoAttribute& a = d.attribute(cls, i);
            const std::string& name = a.name();
            if (cls == eGeoAttribClassPoint && name == GeoDetail::kPositionName) {
                continue;
            }
            if (cls == eGeoAttribClassPrimitive && (isPathAttributeName(_options.pathAttributes, name) || isPackedIntrinsic(name) || (isBezierKind(p.kind) && (name == kGeoBezierOrderAttr || name == kGeoBezierClosedAttr)))) {
                continue;
            }
            if ((cls == eGeoAttribClassPoint && isPathAttributeName(_options.pathAttributes, name)) || ((cls == eGeoAttribClassPoint || cls == eGeoAttribClassPrimitive) && (name == kGeoUsdSourcePathAttr || name == kGeoUsdRootPathAttr || name == kGeoUsdRootXformAttr)) || (cls == eGeoAttribClassDetail && (name == kGeoUsdReadPrimsAttr || name == kGeoUsdReadAttributesAttr))) {
                continue;
            }
            // Records of where geometry was read from and of the prim's state, which a primvar
            // would only shadow.
            if ((cls == eGeoAttribClassPoint || cls == eGeoAttribClassPrimitive) && (name == kGeoUsdXformAttr || name == kGeoUsdMaterialPathAttr || name == kGeoUsdMaterialRefFileAttr || name == kGeoUsdMaterialRefPrimAttr || isPrimStateAttributeName(name))) {
                continue;
            }
            if ((cls == eGeoAttribClassPrimitive) && (name == kGeoUsdFieldAttr)) {
                continue;
            }
            if (!geoNameMatchesPattern(_options.attributes, name)) {
                continue;
            }
            // Detail attributes named with a leading double underscore are solver bookkeeping, not scene data.
            if (cls == eGeoAttribClassDetail && name.compare(0, 2, "__") == 0) {
                continue;
            }
            if (a.isArray()) {
                _warnings.push_back("The array attribute " + name + " is not exported");
                continue;
            }
            if (a.storage() == eGeoStorageString && a.tupleSize() == 1 && geoNameMatchesPattern(_options.relationshipAttributes, name)) {
                PropertyPlan rel;
                rel.relationship = true;
                rel.name = TfToken(TfMakeValidIdentifier(name));
                std::set<SdfPath> seen;
                for (std::size_t offset : elementsOfClass(cls)) {
                    const std::string text(a.getString(offset));
                    if (text.empty()) {
                        continue;
                    }
                    if (!SdfPath::IsValidPathString(text) || !SdfPath(text).IsAbsolutePath()) {
                        _warnings.push_back("The value " + text + " of " + name + " is not an absolute prim path and is not a relationship target");
                        continue;
                    }
                    if (seen.insert(SdfPath(text)).second) {
                        rel.targets.push_back(SdfPath(text));
                    }
                }
                if (!used.insert(rel.name).second) {
                    _warnings.push_back("The attribute " + name + " maps to " + rel.name.GetString() + ", which another attribute already fills; it is not exported");
                    continue;
                }
                p.properties.push_back(std::move(rel));
                continue;
            }
            if (a.storage() == eGeoStorageDict) {
                if (a.tupleSize() != 1) {
                    _warnings.push_back("The dict attribute " + name + " has several components and is not exported");
                    continue;
                }
                if (cls == eGeoAttribClassDetail || (cls == eGeoAttribClassPrimitive && uniformDict(a, p.primitives))) {
                    if (name == "natron" || p.customData.count(name)) {
                        _warnings.push_back("The dict attribute " + name + " collides with another customData key and is not exported");
                        continue;
                    }
                    const std::size_t element = cls == eGeoAttribClassDetail ? 0 : p.primitives.front();
                    p.customData[name] = VtValue(geoDictToVt(*a.getDict(element)));
                    (cls == eGeoAttribClassDetail ? p.detailDictKeys : p.primitiveDictKeys).push_back(name);
                    continue;
                }
            }
            PropertyPlan plan;
            plan.source = eGeoUsdSourceAttribute;
            plan.cls = cls;
            plan.attribute = name;
            plan.interpolation = interpolation;
            plan.custom = geoNameMatchesPattern(_options.customAttributes, name);
            if (plan.custom) {
                plan.interpolation = TfToken();
            } else if (cls != eGeoAttribClassDetail && geoNameMatchesPattern(_options.constantAttributes, name)) {
                plan.firstOnly = true;
                plan.interpolation = UsdGeomTokens->constant;
            }
            const bool f32 = a.storage() == eGeoStorageFloat32;
            if (!plan.custom && name == "N" && f32 && a.tupleSize() == 3) {
                plan.name = UsdGeomTokens->normals;
                plan.typeName = n->Normal3fArray;
                plan.type = findExportType(eGeoStorageFloat32, 3, eGeoTypeInfoNormal);
            } else if (!plan.custom && !plan.firstOnly && (name == "v" || name == "accel") && cls == eGeoAttribClassPoint && (f32 || a.storage() == eGeoStorageFloat64) && a.tupleSize() == 3) {
                // Point-based velocities and accelerations, which motion blur reads, carry no interpolation.
                plan.name = (name == "v") ? UsdGeomTokens->velocities : UsdGeomTokens->accelerations;
                plan.typeName = n->Vector3fArray;
                plan.type = findExportType(eGeoStorageFloat32, 3, eGeoTypeInfoVector);
                plan.interpolation = TfToken();
                plan.toFloat32 = !f32;
            } else if (!plan.custom && name == "uv" && _options.translateUvToSt && f32 && (a.tupleSize() == 2 || a.tupleSize() == 3)) {
                plan.name = TfToken("primvars:st");
                plan.typeName = n->TexCoord2fArray;
                plan.type = findExportType(eGeoStorageFloat32, 2, eGeoTypeInfoTextureCoord);
                plan.toTexCoord2 = a.tupleSize() == 3;
            } else if (!plan.custom && name == "Cd" && f32 && a.tupleSize() == 3) {
                plan.name = TfToken("primvars:displayColor");
                plan.typeName = n->Color3fArray;
                plan.type = findExportType(eGeoStorageFloat32, 3, eGeoTypeInfoColour);
            } else if (!plan.custom && name == "pscale" && (f32 || a.storage() == eGeoStorageFloat64) && a.tupleSize() == 1 && widthsAllowed) {
                plan.name = UsdGeomTokens->widths;
                plan.typeName = n->FloatArray;
                plan.type = findExportType(eGeoStorageFloat32, 1, eGeoTypeInfoNone);
                plan.radiusToWidth = true;
            } else {
                plan.name = TfToken((plan.custom ? std::string() : std::string("primvars:")) + TfMakeValidIdentifier(name));
                if (a.storage() == eGeoStorageDict) {
                    plan.typeName = n->StringArray;
                    plan.dictJson = true;
                } else if (a.storage() == eGeoStorageString) {
                    if (a.tupleSize() != 1) {
                        _warnings.push_back("The string attribute " + name + " has several components and is not exported");
                        continue;
                    }
                    plan.asset = geoNameMatchesPattern(_options.assetPathAttributes, name);
                    plan.typeName = plan.asset ? n->AssetArray : n->StringArray;
                } else if (a.tupleSize() == 1 && geoNameMatchesPattern(_options.booleanAttributes, name)) {
                    plan.boolean = true;
                    plan.typeName = n->BoolArray;
                } else {
                    plan.type = findExportType(a.storage(), a.tupleSize(), a.typeInfo());
                    if (!plan.type) {
                        plan.type = findExportType(a.storage(), 1, eGeoTypeInfoNone);
                        plan.elementSize = a.tupleSize();
                    }
                    if (!plan.type) {
                        _warnings.push_back("The attribute " + name + " has no USD type and is not exported");
                        continue;
                    }
                    plan.typeName = plan.type->scalar.GetArrayType();
                }
                if (!plan.custom && !plan.dictJson && (plan.elementSize <= 1) && geoNameMatchesPattern(_options.singleValueAttributes, name)) {
                    plan.singleValue = true;
                    plan.firstOnly = true;
                    plan.interpolation = UsdGeomTokens->constant;
                    plan.typeName = plan.typeName.GetScalarType();
                }
            }
            // A value reading spread over finer elements, still one value per element of the
            // input's class, goes back at the input's interpolation rather than changing it.
            if (p.sameTypeOnInput && !plan.custom && !plan.firstOnly && (plan.interpolation != UsdGeomTokens->constant)) {
                const GeoUsdInputPrim* input = inputPrim(p.path);
                TfToken inputInterpolation;
                if (input) {
                    const auto found = input->interpolations.find(plan.name);
                    if (found != input->interpolations.end()) {
                        inputInterpolation = found->second;
                    }
                }
                const std::optional<GeoAttribClassEnum> coarse = inputInterpolation.IsEmpty() ? std::nullopt : coarserInputClass(inputInterpolation, cls);
                const bool direction = plan.type && (plan.elementSize <= 1) && !plan.toTexCoord2 && isDirection(plan.type->typeInfo);
                const std::vector<std::vector<std::size_t>> groups = coarse ? groupsOfClass(*coarse, cls) : std::vector<std::vector<std::size_t>>();
                bool oneValueEach = !groups.empty();
                for (std::size_t g = 0; (g < groups.size()) && oneValueEach; ++g) {
                    oneValueEach = direction ? holdsOneDirection(a, groups[g]) : holdsOneValue(a, groups[g]);
                }
                if (oneValueEach && (*coarse == eGeoAttribClassDetail)) {
                    plan.firstOnly = true;
                    plan.interpolation = UsdGeomTokens->constant;
                } else if (oneValueEach) {
                    plan.coarseClass = coarse;
                    plan.interpolation = inputInterpolation;
                }
            }
            if (p.sameTypeOnInput && (cls != eGeoAttribClassDetail)) {
                const GeoUsdInputPrim* input = inputPrim(p.path);
                const bool own = input && ((input->values.count(plan.name) && !input->inherited.count(plan.name)) || input->authored.count(plan.name));
                plan.fillOnly = input && !own && holdsDefault(a, elementsOfClass(cls)) && setSomewhere(a);
            }
            plan.defaultOnly = geoNameMatchesPattern(_options.setDefaultValueAttributes, name);
            plan.indexed = !plan.toFloat32 && !plan.singleValue && !plan.dictJson && plan.name.GetString().rfind("primvars:", 0) == 0 && geoNameMatchesPattern(_options.indexedAttributes, name);
            if (!used.insert(plan.name).second) {
                // A merge of loose points leaves the same name on both vertices and points; other
                // classes sharing a name are a genuine conflict and still warn.
                const bool mergedPointCopy = (cls == eGeoAttribClassPoint) && std::any_of(p.properties.begin(), p.properties.end(), [&](const PropertyPlan& other) { return (other.name == plan.name) && (other.source == eGeoUsdSourceAttribute) && (other.cls == eGeoAttribClassVertex) && (other.attribute == name); });
                if (!mergedPointCopy) {
                    _warnings.push_back("The attribute " + name + " maps to " + plan.name.GetString() + ", which another attribute already fills; it is not exported");
                }
                continue;
            }
            if (plan.indexed) {
                PropertyPlan indices;
                indices.source = eGeoUsdSourceAttribute;
                indices.cls = cls;
                indices.attribute = name;
                indices.name = TfToken(plan.name.GetString() + ":indices");
                indices.typeName = n->IntArray;
                indices.isIndices = true;
                indices.defaultOnly = plan.defaultOnly;
                used.insert(indices.name);
                p.properties.push_back(std::move(plan));
                p.properties.push_back(std::move(indices));
            } else {
                p.properties.push_back(std::move(plan));
            }
        }
    }

    if (!p.detailDictKeys.empty() || !p.primitiveDictKeys.empty()) {
        VtDictionary keys;
        if (!p.detailDictKeys.empty()) {
            keys["detail"] = VtValue(VtStringArray(p.detailDictKeys.begin(), p.detailDictKeys.end()));
        }
        if (!p.primitiveDictKeys.empty()) {
            keys["primitive"] = VtValue(VtStringArray(p.primitiveDictKeys.begin(), p.primitiveDictKeys.end()));
        }
        VtDictionary ns;
        ns["dictKeys"] = VtValue(keys);
        p.customData["natron"] = VtValue(ns);
    }

    if (attributesOnly) {
        return;
    }
    if ((p.kind == eGeoUsdPrimPoints || isCurveKind(p.kind)) && _options.setMissingWidths && !used.count(UsdGeomTokens->widths)) {
        // USD's fallback width of 1.0 would draw each point, or each curve, a unit wide.
        PropertyPlan width;
        width.name = UsdGeomTokens->widths;
        width.typeName = n->FloatArray;
        width.interpolation = UsdGeomTokens->constant;
        width.source = eGeoUsdSourceStatic;
        width.staticDefault = VtValue(VtFloatArray(1, float(_options.defaultPointWidth)));
        used.insert(width.name);
        p.properties.push_back(std::move(width));
    }

    auto groupPlans = [&](GeoAttribClassEnum cls, const TfToken& interpolation) {
        for (const std::string& g : d.groupNames(cls)) {
            PropertyPlan plan;
            plan.source = eGeoUsdSourceGroup;
            plan.cls = cls;
            plan.attribute = g;
            plan.interpolation = interpolation;
            plan.name = TfToken("primvars:" + TfMakeValidIdentifier(g));
            plan.typeName = n->BoolArray;
            if (!used.insert(plan.name).second) {
                _warnings.push_back("The group " + g + " maps to " + plan.name.GetString() + ", which an attribute already fills; it is not exported");
                continue;
            }
            p.properties.push_back(std::move(plan));
        }
    };
    groupPlans(eGeoAttribClassPoint, UsdGeomTokens->vertex);
    if (isCurveKind(p.kind)) {
        groupPlans(eGeoAttribClassPrimitive, UsdGeomTokens->uniform);
    } else if (p.kind == eGeoUsdPrimMesh) {
        for (const std::string& g : d.groupNames(eGeoAttribClassPrimitive)) {
            if (!geoNameMatchesPattern(_options.subsetGroups, g)) {
                continue;
            }
            const GeoElementGroup* group = d.findGroup(eGeoAttribClassPrimitive, g);
            bool any = false;
            for (std::size_t off : p.primitives) {
                if (group->contains(GeoOffset(off))) {
                    any = true;
                    break;
                }
            }
            if (any) {
                p.subsets.emplace_back(TfToken(TfMakeValidIdentifier(g)), g);
            }
        }
    }
}

std::set<TfToken>
GeoUsdConvert::usedChildNames(const Partition& p) const
{
    std::set<TfToken> names;
    for (const auto& subset : p.subsets) {
        names.insert(subset.first);
    }
    const auto addChildName = [&](SdfPath at) {
        if (at.IsEmpty() || at == p.path || !at.HasPrefix(p.path)) {
            return;
        }
        while (at.GetParentPath() != p.path) {
            at = at.GetParentPath();
        }
        names.insert(at.GetNameToken());
    };
    for (const auto& other : _partitions) {
        if (other.get() != &p) {
            addChildName(other->path);
            addChildName(other->prototypesPath);
        }
    }
    if (const SpecEntry* own = findEntry(p.path)) {
        for (const TfToken& child : own->primChildren) {
            names.insert(child);
        }
    }

    return names;
}

void
GeoUsdConvert::planAttributeSubsets(Partition& p)
{
    if (_options.subsetAttributes.empty() || p.transformOnly || p.kind != eGeoUsdPrimMesh) {
        return;
    }
    const GeoDetail& d = *_detail;
    std::set<TfToken> names = usedChildNames(p);
    struct Value {
        std::string text;
        VtValue raw;
        VtIntArray indices;
    };
    for (std::size_t i = 0; i < d.attributeCount(eGeoAttribClassPrimitive); ++i) {
        const GeoAttribute& a = d.attribute(eGeoAttribClassPrimitive, i);
        const std::string& name = a.name();
        if (!geoNameMatchesPattern(_options.subsetAttributes, name)) {
            continue;
        }
        const bool isString = a.storage() == eGeoStorageString;
        const bool isInteger = a.storage() == eGeoStorageInt32 || a.storage() == eGeoStorageInt64;
        if ((!isString && !isInteger) || a.tupleSize() != 1 || a.isArray()) {
            const std::string warning = "The attribute " + name + " is not a single string or integer and makes no subsets";
            if (std::find(_warnings.begin(), _warnings.end(), warning) == _warnings.end()) {
                _warnings.push_back(warning);
            }
            continue;
        }
        std::vector<Value> values;
        std::map<std::string, std::size_t> index;
        bool missing = false;
        for (std::size_t k = 0; k < p.primitives.size(); ++k) {
            const std::size_t off = p.primitives[k];
            Value value;
            if (isString) {
                value.text = std::string(a.getString(off));
                if (value.text.empty()) {
                    missing = true;
                    continue;
                }
                value.raw = VtValue(value.text);
            } else if (a.storage() == eGeoStorageInt32) {
                const std::int32_t v = a.get<std::int32_t>(off);
                value.text = std::to_string(v);
                value.raw = VtValue(int(v));
            } else {
                const std::int64_t v = a.get<std::int64_t>(off);
                value.text = std::to_string(v);
                value.raw = VtValue(v);
            }
            const auto it = index.emplace(value.text, values.size());
            if (it.second) {
                values.push_back(std::move(value));
            }
            values[it.first->second].indices.push_back(int(k));
        }
        if (values.empty()) {
            continue;
        }
        const TfToken family(TfMakeValidIdentifier(name));
        // A family that leaves faces out is not a partition of the mesh.
        p.subsetFamilies.emplace_back(family, missing ? UsdGeomTokens->nonOverlapping : UsdGeomTokens->partition);
        for (Value& value : values) {
            const std::string base = TfMakeValidIdentifier((isInteger || _options.prefixSubsets) ? name + "_" + value.text : value.text);
            TfToken subsetName(base);
            for (std::size_t suffix = 1; !names.insert(subsetName).second; ++suffix) {
                subsetName = TfToken(base + "_" + std::to_string(suffix));
            }
            p.attributeSubsets.push_back(Partition::AttributeSubset { subsetName, family, value.raw, std::move(value.indices) });
        }
    }
}

void
GeoUsdConvert::authorAttributeSubsets(Partition& p,
                                      std::size_t index)
{
    const Tokens& tk = tokens();
    const std::int32_t pi = std::int32_t(index);
    const TfToken materialBind("materialBind");
    const auto uniformToken = [&](const SdfPath& primPath, const TfToken& name, const TfToken& value) {
        PropertyPlan plan;
        plan.name = name;
        plan.typeName = SdfValueTypeNames->Token;
        plan.variability = SdfVariabilityUniform;
        plan.source = eGeoUsdSourceStatic;
        plan.staticDefault = VtValue(value);
        addProperty(primPath, plan).partition = pi;
    };
    for (const auto& [family, type] : p.subsetFamilies) {
        // The material subsets join this family, and authorMaterials() writes its type.
        if (family == materialBind && !p.materialSubsets.empty()) {
            continue;
        }
        uniformToken(p.path, TfToken("subsetFamily:" + family.GetString() + ":familyType"), type);
    }
    for (const Partition::AttributeSubset& subset : p.attributeSubsets) {
        const SdfPath subsetPath = p.path.AppendChild(subset.name);
        SpecEntry& entry = ensurePrim(subsetPath, SdfSpecifierDef, tk.geomSubset);
        entry.partition = pi;
        VtDictionary data;
        data["partitionValue"] = subset.value;
        entry.set(SdfFieldKeys->CustomData, VtValue(data));
        uniformToken(subsetPath, UsdGeomTokens->elementType, UsdGeomTokens->face);
        uniformToken(subsetPath, UsdGeomTokens->familyName, subset.family);
        PropertyPlan indices;
        indices.name = UsdGeomTokens->indices;
        indices.typeName = SdfValueTypeNames->IntArray;
        indices.source = eGeoUsdSourceStatic;
        indices.staticDefault = VtValue(subset.indices);
        addProperty(subsetPath, indices).partition = pi;
    }
}

void
GeoUsdConvert::planMaterials(Partition& p)
{
    if (!_options.bindMaterials || p.transformOnly || (p.kind != eGeoUsdPrimMesh && !isCurveKind(p.kind) && p.kind != eGeoUsdPrimPoints && p.kind != eGeoUsdPrimVolume)) {
        return;
    }
    const GeoDetail& d = *_detail;
    const GeoAttribClassEnum cls = (p.kind == eGeoUsdPrimPoints) ? eGeoAttribClassPoint : eGeoAttribClassPrimitive;
    const std::vector<std::size_t>& elements = (cls == eGeoAttribClassPoint) ? p.points : p.primitives;
    const auto stringAttribute = [&](const char* name) -> const GeoAttribute* {
        const GeoAttribute* a = d.findAttribute(cls, name);

        return (a && a->storage() == eGeoStorageString && a->tupleSize() == 1 && !a->isArray()) ? a : nullptr;
    };
    const GeoAttribute* pathAttribute = stringAttribute(kGeoUsdMaterialPathAttr);
    const GeoAttribute* fileAttribute = stringAttribute(kGeoUsdMaterialRefFileAttr);
    const GeoAttribute* primAttribute = stringAttribute(kGeoUsdMaterialRefPrimAttr);
    if (!pathAttribute && !fileAttribute && !primAttribute) {
        return;
    }

    std::set<std::string> warned;
    const auto warnOnce = [&](const std::string& text) {
        if (warned.insert(text).second) {
            _warnings.push_back(text);
        }
    };
    std::set<TfToken> names = usedChildNames(p);
    for (const Partition::AttributeSubset& subset : p.attributeSubsets) {
        names.insert(subset.name);
    }
    std::map<std::string, SdfPath> resolved;
    const auto resolveTarget = [&](const std::string& text) -> SdfPath {
        const auto known = resolved.find(text);
        if (known != resolved.end()) {
            return known->second;
        }
        SdfPath result;
        if (!SdfPath::IsValidPathString(text) || !SdfPath(text).IsAbsolutePath() || !SdfPath(text).IsPrimPath()) {
            warnOnce("The material path " + text + " is not an absolute prim path and is not bound");
        } else {
            const SdfPath target(text);
            const GeoUsdInputPrim* input = inputPrim(target);
            if (!input) {
                if (_options.inputScene) {
                    warnOnce("The material " + text + " is not in the input scene; it is bound anyway");
                }
                result = target;
            } else if (input->isMaterial) {
                result = target;
            } else if (!input->boundMaterial.IsEmpty()) {
                result = input->boundMaterial;
            } else {
                warnOnce("The prim " + text + " is not a Material and has no binding to copy; it is not bound");
            }
        }
        resolved.emplace(text, result);

        return result;
    };
    std::map<std::pair<std::string, std::string>, SdfPath> referenced;
    const auto referencedMaterial = [&](const std::string& file, const std::string& prim) -> SdfPath {
        const auto key = std::make_pair(file, prim);
        const auto known = referenced.find(key);
        if (known != referenced.end()) {
            return known->second;
        }
        SdfPath primPath;
        if (!prim.empty()) {
            if (SdfPath::IsValidPathString(prim) && SdfPath(prim).IsAbsolutePath() && SdfPath(prim).IsPrimPath()) {
                primPath = SdfPath(prim);
            } else {
                warnOnce("The material reference prim " + prim + " is not an absolute prim path; the file's default prim is used");
            }
        }
        Partition::MaterialRef ref;
        for (std::size_t k = p.materialRefs.size();; ++k) {
            ref.name = TfToken("material_" + std::to_string(k));
            if (names.insert(ref.name).second) {
                break;
            }
        }
        ref.file = file;
        ref.prim = primPath;
        const SdfPath material = p.path.AppendChild(ref.name);
        p.materialRefs.push_back(std::move(ref));
        referenced.emplace(key, material);

        return material;
    };

    struct Group {
        SdfPath material;
        VtIntArray indices;
    };
    std::vector<Group> groups;
    std::map<SdfPath, std::size_t> groupOf;
    std::size_t unbound = 0;
    for (std::size_t i = 0; i < elements.size(); ++i) {
        SdfPath material;
        const std::string pathText = pathAttribute ? std::string(pathAttribute->getString(elements[i])) : std::string();
        if (!pathText.empty()) {
            material = resolveTarget(pathText);
        } else {
            const std::string file = fileAttribute ? std::string(fileAttribute->getString(elements[i])) : std::string();
            const std::string prim = primAttribute ? std::string(primAttribute->getString(elements[i])) : std::string();
            if (!file.empty() || !prim.empty()) {
                material = referencedMaterial(file, prim);
            }
        }
        if (material.IsEmpty()) {
            ++unbound;
            continue;
        }
        const auto it = groupOf.emplace(material, groups.size());
        if (it.second) {
            groups.push_back(Group { material, VtIntArray() });
        }
        groups[it.first->second].indices.push_back(int(i));
    }
    if (groups.empty()) {
        return;
    }
    // Bindings the input already resolves to, face for face, are left to it, so that materials
    // read back from a prim write nothing new over it.
    const GeoUsdInputPrim* input = p.sameTypeOnInput ? inputPrim(p.path) : nullptr;
    if (input) {
        bool same = true;
        if (p.kind == eGeoUsdPrimMesh) {
            const auto counts = input->values.find(UsdGeomTokens->faceVertexCounts);
            same = (counts != input->values.end()) && counts->second.IsHolding<VtIntArray>() && (counts->second.UncheckedGet<VtIntArray>().size() == elements.size());
        }
        std::vector<SdfPath> before(elements.size(), input->primMaterial);
        for (const GeoUsdInputPrim::MaterialSubset& subset : input->materialSubsets) {
            for (int i : subset.indices) {
                if ((i >= 0) && (std::size_t(i) < before.size())) {
                    before[std::size_t(i)] = subset.material;
                }
            }
        }
        for (const Group& group : groups) {
            for (int i : group.indices) {
                same = same && (before[std::size_t(i)] == group.material);
            }
        }
        if (same) {
            return;
        }
    }
    if (p.kind != eGeoUsdPrimMesh) {
        if (groups.size() > 1) {
            warnOnce("The prim " + p.path.GetString() + " holds several materials, and only meshes bind them per face; the first is bound");
        }
        p.boundMaterial = groups.front().material;

        return;
    }

    // The input's own materialBind subsets keep their names: one binding the same material takes
    // its faces, and the rest are emptied, so that no face stays in two subsets of the family. A
    // group subset of the same name, read from that subset, gives way to it.
    const std::vector<GeoUsdInputPrim::MaterialSubset> noSubsets;
    const std::vector<GeoUsdInputPrim::MaterialSubset>& inputSubsets = input ? input->materialSubsets : noSubsets;
    const auto isGroupSubset = [&](const TfToken& name) {
        return std::any_of(p.subsets.begin(), p.subsets.end(), [&](const auto& subset) { return subset.first == name; });
    };
    std::vector<char> available(inputSubsets.size(), 0);
    for (std::size_t k = 0; k < inputSubsets.size(); ++k) {
        available[k] = !names.count(inputSubsets[k].name) || isGroupSubset(inputSubsets[k].name);
    }
    for (const GeoUsdInputPrim::MaterialSubset& subset : inputSubsets) {
        names.insert(subset.name);
    }
    const auto takeInputSubset = [&](std::size_t k) {
        available[k] = 0;
        const TfToken& name = inputSubsets[k].name;
        p.subsets.erase(std::remove_if(p.subsets.begin(), p.subsets.end(), [&](const auto& subset) { return subset.first == name; }), p.subsets.end());

        return name;
    };
    if (groups.size() == 1 && unbound == 0) {
        p.boundMaterial = groups.front().material;
    } else {
        for (Group& group : groups) {
            TfToken name;
            for (std::size_t k = 0; k < inputSubsets.size() && name.IsEmpty(); ++k) {
                if (available[k] && inputSubsets[k].material == group.material) {
                    name = takeInputSubset(k);
                }
            }
            if (name.IsEmpty()) {
                const std::string base = TfMakeValidIdentifier(group.material.GetName());
                name = TfToken(base);
                for (std::size_t suffix = 1; !names.insert(name).second; ++suffix) {
                    name = TfToken(base + "_" + std::to_string(suffix));
                }
            }
            p.materialSubsets.push_back(Partition::MaterialSubset { name, group.material, std::move(group.indices) });
        }
    }
    for (std::size_t k = 0; k < inputSubsets.size(); ++k) {
        if (available[k]) {
            const SdfPath material = inputSubsets[k].material;
            const TfToken name = takeInputSubset(k);
            p.materialSubsets.push_back(Partition::MaterialSubset { name, material, VtIntArray() });
        }
    }
}

void
GeoUsdConvert::planPrimState(Partition& p)
{
    if (p.kind == eGeoUsdPrimOverride) {
        return;
    }
    const GeoDetail& d = *_detail;
    const bool onPoints = p.kind == eGeoUsdPrimPoints || p.kind == eGeoUsdPrimTyped;
    const GeoAttribClassEnum cls = onPoints ? eGeoAttribClassPoint : eGeoAttribClassPrimitive;
    const std::vector<std::size_t>& elements = onPoints ? p.points : p.primitives;
    if (elements.empty()) {
        return;
    }
    const auto warnDiffers = [&](const char* name, const std::string& first) {
        _warnings.push_back("The prim " + p.path.GetString() + " holds several values of " + name + "; the first, " + first + ", is used");
    };
    const auto firstString = [&](const char* name) -> std::string {
        const GeoAttribute* a = d.findAttribute(cls, name);
        if (!a || a->storage() != eGeoStorageString || a->tupleSize() != 1 || a->isArray()) {
            return std::string();
        }
        std::string first;
        bool warned = false;
        for (std::size_t off : elements) {
            const std::string text(a->getString(off));
            if (text.empty()) {
                continue;
            }
            if (first.empty()) {
                first = text;
            } else if (text != first && !warned) {
                warnDiffers(name, first);
                warned = true;
            }
        }

        return first;
    };
    const auto pathList = [&](const char* name) {
        SdfPathVector paths;
        for (const std::string& item : splitList(firstString(name))) {
            if (!SdfPath::IsValidPathString(item) || !SdfPath(item).IsAbsolutePath() || !SdfPath(item).IsPrimPath()) {
                _warnings.push_back("The value " + item + " of " + name + " is not an absolute prim path and is skipped");
            } else if (std::find(paths.begin(), paths.end(), SdfPath(item)) == paths.end()) {
                paths.push_back(SdfPath(item));
            }
        }

        return paths;
    };

    Partition::PrimState& state = p.state;
    if (const GeoAttribute* a = d.findAttribute(cls, kGeoUsdActiveAttr)) {
        if (geoIsNumeric(*a) && a->tupleSize() == 1) {
            bool warned = false;
            for (std::size_t off : elements) {
                double value = 0.;
                geoReadNumeric(*a, off, std::span<double>(&value, 1));
                if (!state.hasActive) {
                    state.hasActive = true;
                    state.active = value != 0.;
                } else if ((value != 0.) != state.active && !warned) {
                    warnDiffers(kGeoUsdActiveAttr, state.active ? "1" : "0");
                    warned = true;
                }
            }
        }
    }
    if (p.kind != eGeoUsdPrimInstancer) {
        const std::string visibility = firstString(kGeoUsdVisibilityAttr);
        if (visibility == "inherited" || visibility == "invisible") {
            state.visibility = TfToken(visibility);
        } else if (!visibility.empty()) {
            _warnings.push_back("The visibility " + visibility + " is not inherited or invisible and is skipped");
        }
    }
    const std::string purpose = firstString(kGeoUsdPurposeAttr);
    if (purpose == "default" || purpose == "render" || purpose == "proxy" || purpose == "guide") {
        state.purpose = TfToken(purpose);
    } else if (!purpose.empty()) {
        _warnings.push_back("The purpose " + purpose + " is not default, render, proxy or guide and is skipped");
    }
    state.kind = TfToken(firstString(kGeoUsdKindAttr));
    state.inherits = pathList(kGeoUsdInheritsAttr);
    state.specializes = pathList(kGeoUsdSpecializesAttr);
    for (const std::string& schema : splitList(firstString(kGeoUsdApiSchemasAttr))) {
        const TfToken token(schema);
        if (std::find(state.apiSchemas.begin(), state.apiSchemas.end(), token) == state.apiSchemas.end()) {
            state.apiSchemas.push_back(token);
        }
    }
    if (p.kind != eGeoUsdPrimTyped && !firstString(kGeoUsdPrimTypeAttr).empty()) {
        _warnings.push_back(std::string("The prim ") + p.path.GetString() + " holds " + kGeoUsdPrimTypeAttr + ", which only gives a type to a point that also has a path; it is skipped");
    }
}

void
GeoUsdConvert::authorPrimState(Partition& p,
                               std::size_t index)
{
    const Partition::PrimState& state = p.state;
    const auto it = _specs.find(p.path);
    if (it == _specs.end()) {
        return;
    }
    SpecEntry& entry = it->second;
    if (state.hasActive) {
        entry.set(SdfFieldKeys->Active, VtValue(state.active));
    }
    if (!state.kind.IsEmpty()) {
        entry.set(SdfFieldKeys->Kind, VtValue(state.kind));
    }
    if (!state.inherits.empty()) {
        SdfPathListOp inherits;
        inherits.SetPrependedItems(state.inherits);
        entry.set(SdfFieldKeys->InheritPaths, VtValue(inherits));
    }
    if (!state.specializes.empty()) {
        SdfPathListOp specializes;
        specializes.SetPrependedItems(state.specializes);
        entry.set(SdfFieldKeys->Specializes, VtValue(specializes));
    }
    if (!state.apiSchemas.empty()) {
        const TfToken apiSchemas("apiSchemas");
        std::vector<TfToken> items;
        if (const VtValue* existing = entry.get(apiSchemas)) {
            if (existing->IsHolding<SdfTokenListOp>()) {
                items = existing->UncheckedGet<SdfTokenListOp>().GetPrependedItems();
            }
        }
        for (const TfToken& schema : state.apiSchemas) {
            if (std::find(items.begin(), items.end(), schema) == items.end()) {
                items.push_back(schema);
            }
        }
        SdfTokenListOp schemas;
        schemas.SetPrependedItems(items);
        entry.set(apiSchemas, VtValue(schemas));
    }
    const auto tokenProperty = [&](const TfToken& name, const TfToken& value, SdfVariability variability) {
        PropertyPlan plan;
        plan.name = name;
        plan.typeName = SdfValueTypeNames->Token;
        plan.variability = variability;
        plan.source = eGeoUsdSourceStatic;
        plan.staticDefault = VtValue(value);
        addProperty(p.path, plan).partition = std::int32_t(index);
    };
    if (!state.visibility.IsEmpty()) {
        tokenProperty(UsdGeomTokens->visibility, state.visibility, SdfVariabilityVarying);
    }
    if (!state.purpose.IsEmpty()) {
        tokenProperty(UsdGeomTokens->purpose, state.purpose, SdfVariabilityUniform);
    }
}

void
GeoUsdConvert::authorMaterials(Partition& p,
                               std::size_t index)
{
    const Tokens& tk = tokens();
    const std::int32_t pi = std::int32_t(index);
    const TfToken apiSchemas("apiSchemas");
    const TfToken bindingApi("MaterialBindingAPI");
    const TfToken bindingName("material:binding");

    const auto bind = [&](SpecEntry& entry, const SdfPath& primPath, const SdfPath& material) {
        SdfTokenListOp schemas;
        schemas.SetPrependedItems({ bindingApi });
        entry.set(apiSchemas, VtValue(schemas));
        PropertyPlan rel;
        rel.name = bindingName;
        rel.relationship = true;
        rel.variability = SdfVariabilityUniform;
        rel.targets.push_back(material);
        addProperty(primPath, rel).partition = pi;
    };
    const auto uniformToken = [&](const SdfPath& primPath, const char* name, const char* value) {
        PropertyPlan plan;
        plan.name = TfToken(name);
        plan.typeName = SdfValueTypeNames->Token;
        plan.variability = SdfVariabilityUniform;
        plan.source = eGeoUsdSourceStatic;
        plan.staticDefault = VtValue(TfToken(value));
        addProperty(primPath, plan).partition = pi;
    };

    for (const Partition::MaterialRef& ref : p.materialRefs) {
        SpecEntry& entry = ensurePrim(p.path.AppendChild(ref.name), SdfSpecifierDef, TfToken("Material"));
        entry.partition = pi;
        SdfReferenceListOp refs;
        refs.SetPrependedItems({ SdfReference(ref.file, ref.prim) });
        entry.set(SdfFieldKeys->References, VtValue(refs));
    }
    if (!p.boundMaterial.IsEmpty()) {
        bind(ensurePrim(p.path, SdfSpecifierDef, TfToken()), p.path, p.boundMaterial);
    }
    if (p.materialSubsets.empty()) {
        return;
    }
    uniformToken(p.path, "subsetFamily:materialBind:familyType", "nonOverlapping");
    for (const Partition::MaterialSubset& subset : p.materialSubsets) {
        const SdfPath subsetPath = p.path.AppendChild(subset.name);
        SpecEntry& entry = ensurePrim(subsetPath, SdfSpecifierDef, tk.geomSubset);
        entry.partition = pi;
        uniformToken(subsetPath, "elementType", "face");
        uniformToken(subsetPath, "familyName", "materialBind");
        PropertyPlan indices;
        indices.name = UsdGeomTokens->indices;
        indices.typeName = SdfValueTypeNames->IntArray;
        indices.source = eGeoUsdSourceStatic;
        indices.staticDefault = VtValue(subset.indices);
        addProperty(subsetPath, indices).partition = pi;
        bind(entry, subsetPath, subset.material);
    }
}

void
GeoUsdConvert::trimInputOverrides(Partition& p)
{
    // A transform-only over writes nothing the input could already hold.
    if (p.transformOnly || !p.sameTypeOnInput || (p.kind != eGeoUsdPrimMesh && !isCurveKind(p.kind) && p.kind != eGeoUsdPrimPoints)) {
        return;
    }
    const GeoUsdInputPrim& input = *inputPrim(p.path);
    auto values = std::make_shared<GeoUsdValueMap>();
    std::unordered_map<TfToken, std::vector<double>, TfToken::HashFunctor> magnitudes;
    buildValues(p, *values, &magnitudes);

    const auto inputValue = [&](const TfToken& name) -> const VtValue* {
        const auto it = input.values.find(name);

        return it == input.values.end() ? nullptr : &it->second;
    };
    const auto unchanged = [&](const TfToken& name) {
        const auto it = values->find(p.path.AppendProperty(name));
        const VtValue* before = inputValue(name);

        return it != values->end() && before && *before == it->second;
    };
    // Values carried into the prim's space and back differ from the input's by rounding alone
    // when nothing was edited.
    const auto withinRounding = [&](const TfToken& name) {
        const auto it = values->find(p.path.AppendProperty(name));
        const VtValue* before = inputValue(name);
        if (it == values->end() || !before) {
            return false;
        }
        if (*before == it->second) {
            return true;
        }
        std::vector<GfVec3d> written;
        std::vector<GfVec3d> source;
        if (!vec3Elements(it->second, &written) || !vec3Elements(*before, &source) || (written.size() != source.size())) {
            return false;
        }
        const auto lengths = magnitudes.find(name);
        const bool haveLengths = (lengths != magnitudes.end()) && (lengths->second.size() == written.size());
        for (std::size_t i = 0; i < written.size(); ++i) {
            const double component = haveLengths ? lengths->second[i] : written[i].GetLength();
            const double tolerance = 16. * FLT_EPSILON * std::max(source[i].GetLength(), component);
            const GfVec3d delta = written[i] - source[i];
            if ((std::abs(delta[0]) > tolerance) || (std::abs(delta[1]) > tolerance) || (std::abs(delta[2]) > tolerance)) {
                return false;
            }
        }

        return true;
    };
    const bool keepPoints = forcedValue(p.path, UsdGeomTokens->points) || !withinRounding(UsdGeomTokens->points);
    if (keepPoints && values->count(p.path.AppendProperty(UsdGeomTokens->points))) {
        _keptValues.push_back(p.path.AppendProperty(UsdGeomTokens->points));
    }
    const TfToken topologyNames[] = { UsdGeomTokens->faceVertexCounts, UsdGeomTokens->faceVertexIndices, UsdGeomTokens->curveVertexCounts };
    const auto isTopology = [&](const TfToken& name) {
        return std::find(std::begin(topologyNames), std::end(topologyNames), name) != std::end(topologyNames);
    };
    bool sameTopology = true;
    for (const PropertyPlan& plan : p.properties) {
        if (isTopology(plan.name) && !unchanged(plan.name)) {
            sameTopology = false;
        }
    }

    if (!sameTopology && (_options.topology == eGeoUsdTopologyNone)) {
        _droppedTopology.push_back(p.path);
    }

    std::vector<PropertyPlan> kept;
    std::vector<PropertyPlan> blocks;
    for (PropertyPlan& plan : p.properties) {
        bool keep;
        if (plan.fillOnly) {
            keep = forcedValue(p.path, plan.name);
        } else if ((plan.name == UsdGeomTokens->points) || (plan.name == UsdGeomTokens->extent)) {
            keep = keepPoints;
        } else if ((plan.name == UsdGeomTokens->normals) || magnitudes.count(plan.name)) {
            // Vectors and normals are carried through the prim's transform like the points.
            keep = forcedValue(p.path, plan.name) || !withinRounding(plan.name);
            if (keep) {
                _keptValues.push_back(p.path.AppendProperty(plan.name));
            }
        } else if (plan.name == UsdGeomTokens->subdivisionScheme && p.subdivision) {
            // Only polygon meshes become subdivision surfaces: a mesh the input already gives
            // another scheme (loop, bilinear) keeps it.
            const VtValue* before = inputValue(plan.name);
            const TfToken scheme = before ? before->GetWithDefault<TfToken>() : TfToken();
            keep = scheme.IsEmpty() || (scheme == UsdGeomTokens->none) || (scheme == UsdGeomTokens->catmullClark);
        } else if (isTopology(plan.name) || plan.source == eGeoUsdSourceStatic) {
            keep = !sameTopology;
        } else {
            keep = !unchanged(plan.name);
        }
        if (!keep) {
            values->erase(p.path.AppendProperty(plan.name));
            continue;
        }
        // The input's indices would otherwise re-index the flattened values written here.
        const TfToken indices(plan.name.GetString() + ":indices");
        if (!plan.relationship && !plan.indexed && inputValue(indices)) {
            PropertyPlan block;
            block.name = indices;
            block.typeName = SdfValueTypeNames->IntArray;
            block.source = eGeoUsdSourceStatic;
            block.staticDefault = VtValue(SdfValueBlock());
            blocks.push_back(std::move(block));
        }
        kept.push_back(std::move(plan));
    }
    for (PropertyPlan& block : blocks) {
        kept.push_back(std::move(block));
    }
    p.properties = std::move(kept);
    if (sameTopology) {
        p.subsets.clear();
    }
    p.values = values;
}

void
GeoUsdConvert::planRemovedAttributeBlocks(Partition& p)
{
    if (_removedAttributes.empty() || !p.editsSource || !p.onInput) {
        return;
    }
    const GeoUsdInputPrim* input = inputPrim(p.path);
    if (!input) {
        return;
    }
    const auto planned = [&](const TfToken& name) {
        return std::any_of(p.properties.begin(), p.properties.end(), [&](const PropertyPlan& plan) { return plan.name == name; });
    };
    const auto block = [&](const TfToken& name, const SdfValueTypeName& typeName, SdfVariability variability, bool custom) {
        PropertyPlan plan;
        plan.name = name;
        plan.typeName = typeName;
        plan.variability = variability;
        plan.custom = custom;
        plan.source = eGeoUsdSourceStatic;
        plan.staticDefault = VtValue(SdfValueBlock());
        p.properties.push_back(std::move(plan));
    };
    for (const TfToken& property : _removedAttributes) {
        const auto it = input->blockable.find(property);
        if ((it == input->blockable.end()) || planned(property)) {
            continue;
        }
        block(property, it->second.typeName, it->second.variability, it->second.custom);
        const TfToken indices(property.GetString() + ":indices");
        if (it->second.indexed && !planned(indices)) {
            block(indices, SdfValueTypeNames->IntArray, SdfVariabilityVarying, false);
        }
    }
}

bool
GeoUsdConvert::setSomewhere(const GeoAttribute& attribute)
{
    const auto found = _setSomewhere.find(&attribute);
    if (found != _setSomewhere.end()) {
        return found->second;
    }
    std::vector<std::size_t> all(attribute.size());
    std::iota(all.begin(), all.end(), std::size_t(0));
    const bool set = !holdsDefault(attribute, all);
    _setSomewhere.emplace(&attribute, set);

    return set;
}

const GeoUsdInputPrim*
GeoUsdConvert::inputPrim(const SdfPath& path) const
{
    return _options.inputScene ? _options.inputScene->find(path) : nullptr;
}

GfMatrix4d
GeoUsdConvert::frameOf(const SdfPath& path) const
{
    for (SdfPath at = path; !at.IsEmpty() && at != SdfPath::AbsoluteRootPath(); at = at.GetParentPath()) {
        if (const GeoUsdInputPrim* input = inputPrim(at)) {
            return input->world;
        }
    }

    return GfMatrix4d(1.);
}

GfMatrix4d
GeoUsdConvert::adjustedFrame(const SdfPath& path) const
{
    return placesUnsourced() ? frameOf(path) : GfMatrix4d(1.);
}

GfMatrix4d
GeoUsdConvert::localParent(const Partition& p) const
{
    if (!placesUnsourced()) {
        return GfMatrix4d(1.);
    }
    if (const GeoUsdInputPrim* input = inputPrim(p.path)) {
        return input->parentWorld;
    }

    return frameOf(p.path.GetParentPath());
}

GfMatrix4d
GeoUsdConvert::transformOnlyValue(const Partition& p) const
{
    // Meshes, curves and points carry no transform of their own, so the over keeps the input's
    // local transform, or places a new prim at the world origin.
    if (const GeoUsdInputPrim* input = inputPrim(p.path)) {
        return relativeTo(input->world, input->parentWorld);
    }

    return relativeTo(p.detailToWorld, adjustedFrame(p.path.GetParentPath()));
}

GfMatrix4d
GeoUsdConvert::ownTransform(const Partition& p) const
{
    const GeoDetail& d = *_detail;
    if (p.kind == eGeoUsdPrimXform) {
        return relativeTo(geoUsdMatrix(geoPackedTransform(d, GeoOffset(p.primitives.front()))) * p.detailToWorld, localParent(p));
    }
    if (p.kind == eGeoUsdPrimTyped) {
        return relativeTo(pointTransform(d, GeoOffset(p.points.front())) * p.detailToWorld, localParent(p));
    }
    if (p.kind == eGeoUsdPrimOverride) {
        return relativeTo(geoUsdMatrix(geoPackedTransform(d, GeoOffset(p.primitives.front()))), overrideParent(p));
    }
    if (placesOwnSource(p)) {
        return p.world;
    }

    return transformOnlyValue(p);
}

GfMatrix4d
GeoUsdConvert::toPrimSpace(const Partition& p,
                           GeoAttribClassEnum cls,
                           std::size_t off) const
{
    if (!_options.placeAtSource) {
        return GfMatrix4d(1.);
    }
    const GeoDetail& d = *_detail;
    const GeoAttribute* source = usdSourceAttribute(d, cls);
    if (!source || (source->get<std::int32_t>(off) <= 0)) {
        return p.unsourcedToPrim;
    }
    if (namesSource(source, off, p.path)) {
        return relativeTo(GfMatrix4d(1.), recordedMatrix(d, cls, kGeoUsdXformAttr, off));
    }
    // Geometry moved off its source prim keeps its place in the world, which takes the input's
    // prims to know; editing in place without them, it is written as it is, like new geometry.
    if (editsInPlace() && !_options.inputScene) {
        return GfMatrix4d(1.);
    }

    return relativeTo(recordedMatrix(d, cls, kGeoUsdRootXformAttr, off), p.world);
}

GfMatrix4d
GeoUsdConvert::overrideParent(const Partition& p) const
{
    // The packed transform and its parent's are both in detail space, so their quotient is the
    // prim's local transform whatever frame the detail was read in.
    return geoUsdMatrix(geoPackedUSDParentTransform(*_detail, GeoOffset(p.primitives.front())));
}

void
GeoUsdConvert::addPartitionSpecs(std::size_t index)
{
    const Tokens& tk = tokens();
    Partition& p = *_partitions[index];
    const std::int32_t pi = std::int32_t(index);

    TfToken typeName;
    SdfSpecifier specifier = SdfSpecifierDef;
    switch (p.kind) {
    case eGeoUsdPrimMesh:
        typeName = tk.mesh;
        break;
    case eGeoUsdPrimCurves:
    case eGeoUsdPrimBezierCurves:
    case eGeoUsdPrimBezierCurvesClosed:
        typeName = tk.basisCurves;
        break;
    case eGeoUsdPrimPoints:
        typeName = tk.points;
        break;
    case eGeoUsdPrimInstancer:
        typeName = tk.pointInstancer;
        break;
    case eGeoUsdPrimNativeInstances:
        typeName = tk.xform;
        break;
    case eGeoUsdPrimXform:
        typeName = tk.xform;
        break;
    case eGeoUsdPrimTyped:
        typeName = p.primType;
        break;
    case eGeoUsdPrimOverride:
        break;
    case eGeoUsdPrimVolume:
        typeName = tk.volume;
        break;
    }
    if (p.overlay) {
        specifier = SdfSpecifierOver;
        // An over of the same type leaves the input's type alone, as does one of a source prim
        // the input does not tell the type of.
        if (p.sameTypeOnInput || (p.editsSource && !p.onInput)) {
            typeName = TfToken();
        }
    }
    SpecEntry& own = ensurePrim(p.path, specifier, typeName);
    if (own.partition < 0) {
        // An earlier partition below may have created this prim as a defined intermediate; the
        // mode decides, so an overlay is not defined just because packed geometry sits under it.
        own.set(SdfFieldKeys->Specifier, VtValue(specifier));
        if (typeName.IsEmpty()) {
            own.erase(SdfFieldKeys->TypeName);
        }
    }
    own.partition = pi;
    if (!p.customData.empty()) {
        own.set(SdfFieldKeys->CustomData, VtValue(p.customData));
    }
    for (const PropertyPlan& plan : p.properties) {
        addProperty(p.path, plan).partition = pi;
    }

    for (std::size_t i = 0; i < p.fields.size(); ++i) {
        const GeoOffset off = GeoOffset(p.primitives[i]);
        const SdfPath& fieldPath = p.fieldPrims[i];
        ensurePrim(fieldPath, SdfSpecifierDef, tk.openVDBAsset).partition = pi;
        PropertyPlan file;
        file.name = UsdVolTokens->filePath;
        file.typeName = SdfValueTypeNames->Asset;
        addProperty(fieldPath, file).partition = pi;
        const auto token = [&](const TfToken& name, const std::string& value) {
            PropertyPlan plan;
            plan.name = name;
            plan.typeName = SdfValueTypeNames->Token;
            plan.source = eGeoUsdSourceStatic;
            plan.staticDefault = VtValue(TfToken(value));
            addProperty(fieldPath, plan).partition = pi;
        };
        const GeoVDBFieldInfo info = geoVDBFieldInfo(*geoVDBGrid(*_detail, off));
        token(UsdVolTokens->fieldName, volumeStoredName(*_detail, recordedFieldAttribute(*_detail), off));
        // Always authored: an input field's index is into its own file, not the volume's.
        PropertyPlan index;
        index.name = UsdVolTokens->fieldIndex;
        index.typeName = SdfValueTypeNames->Int;
        index.source = eGeoUsdSourceStatic;
        index.staticDefault = VtValue(p.fieldIndices[i]);
        addProperty(fieldPath, index).partition = pi;
        if (!info.dataType.empty()) {
            token(UsdVolTokens->fieldDataType, info.dataType);
        }
        token(UsdVolTokens->vectorDataRoleHint, info.roleHint);
        token(UsdVolTokens->fieldClass, info.gridClass);
    }

    for (const auto& [name, group] : p.subsets) {
        const SdfPath subsetPath = p.path.AppendChild(name);
        ensurePrim(subsetPath, SdfSpecifierDef, tk.geomSubset).partition = pi;
        PropertyPlan elementType;
        elementType.name = UsdGeomTokens->elementType;
        elementType.typeName = SdfValueTypeNames->Token;
        elementType.variability = SdfVariabilityUniform;
        elementType.source = eGeoUsdSourceStatic;
        elementType.staticDefault = VtValue(UsdGeomTokens->face);
        addProperty(subsetPath, elementType).partition = pi;
        PropertyPlan indices;
        indices.name = UsdGeomTokens->indices;
        indices.typeName = SdfValueTypeNames->IntArray;
        addProperty(subsetPath, indices).partition = pi;
    }

    authorAttributeSubsets(p, index);
    authorMaterials(p, index);
    authorPrimState(p, index);

    if (p.prototypes.empty()) {
        return;
    }
    if (p.kind == eGeoUsdPrimXform) {
        // The packed contents are converted at the Xform's own path; the Xform keeps its own
        // entry, which carries the transform, and the contents answer for everything below it.
        const GeoUsdConvert& contents = *p.prototypes.front();
        const auto root = contents._specs.find(contents._topPath);
        if (root != contents._specs.end()) {
            for (const TfToken& child : root->second.primChildren) {
                _specs[p.path].primChildren.push_back(child);
            }
        }
        for (const auto& [path, entry] : contents._specs) {
            if (path == contents._topPath) {
                continue;
            }
            SpecEntry marker;
            marker.type = entry.type;
            marker.partition = pi;
            marker.prototype = 0;
            _specs[path] = std::move(marker);
        }

        return;
    }
    const SdfPath container = p.prototypesPath;
    // Native instances keep their prototypes under a class so they are not drawn in place;
    // a point instancer's prototypes are only drawn through the instancer.
    const bool asClass = p.kind == eGeoUsdPrimNativeInstances;
    SpecEntry& containerEntry = ensurePrim(container, SdfSpecifierDef, asClass ? TfToken() : tk.scope);
    containerEntry.partition = pi;
    if (asClass) {
        containerEntry.set(SdfFieldKeys->Specifier, VtValue(SdfSpecifierClass));
        containerEntry.fields.erase(std::remove_if(containerEntry.fields.begin(), containerEntry.fields.end(),
                                                   [](const auto& f) { return f.first == SdfFieldKeys->TypeName; }),
                                    containerEntry.fields.end());
    }
    for (std::size_t k = 0; k < p.prototypes.size(); ++k) {
        const GeoUsdConvert& proto = *p.prototypes[k];
        _specs[container].primChildren.push_back(proto._topPath.GetNameToken());
        for (const auto& [path, entry] : proto._specs) {
            SpecEntry marker;
            marker.type = entry.type;
            marker.partition = pi;
            marker.prototype = std::int32_t(k);
            _specs[path] = std::move(marker);
        }
    }

    if (p.kind != eGeoUsdPrimNativeInstances) {
        return;
    }
    const GfMatrix4d frame = adjustedFrame(p.path);
    p.instanceCommon.assign(p.primitives.size(), 0);
    bool warnedShear = false;
    const auto opPlan = [&](const SdfPath& instancePath, const TfToken& name, const SdfValueTypeName& type) {
        PropertyPlan op;
        op.name = name;
        op.typeName = type;
        addProperty(instancePath, op).partition = pi;
    };
    const GeoAttribute* lod = viewportLodAttribute(*_detail);
    for (std::size_t i = 0; i < p.primitives.size(); ++i) {
        const SdfPath instancePath = p.path.AppendChild(TfToken("instance_" + std::to_string(i)));
        SpecEntry& instance = ensurePrim(instancePath, SdfSpecifierDef, tk.xform);
        instance.partition = pi;
        instance.set(SdfFieldKeys->Instanceable, VtValue(true));
        SdfReferenceListOp refs;
        refs.SetPrependedItems({ SdfReference(std::string(), p.prototypes[std::size_t(p.instancePrototype[i])]->_topPath) });
        instance.set(SdfFieldKeys->References, VtValue(refs));
        if (_options.useXformCommonAPI) {
            const GfMatrix4d world = geoUsdMatrix(geoPackedTransform(*_detail, GeoOffset(p.primitives[i])));
            p.instanceCommon[i] = !forcedMatrix(instancePath) && !shears(relativeTo(world * p.detailToWorld, frame));
            if (!p.instanceCommon[i]) {
                _matrixTransforms.push_back(instancePath);
                if (!warnedShear) {
                    _warnings.push_back("Some instances under " + p.path.GetString() + " shear on at least one frame, which XformCommonAPI cannot hold; they are written as matrices");
                    warnedShear = true;
                }
            }
        }
        VtTokenArray ops;
        if (p.instanceCommon[i]) {
            opPlan(instancePath, tk.xformOpTranslate, SdfValueTypeNames->Double3);
            opPlan(instancePath, tk.xformOpRotateXYZ, SdfValueTypeNames->Float3);
            opPlan(instancePath, tk.xformOpScale, SdfValueTypeNames->Float3);
            ops = VtTokenArray { tk.xformOpTranslate, tk.xformOpRotateXYZ, tk.xformOpScale };
        } else {
            opPlan(instancePath, tk.xformOpTransform, SdfValueTypeNames->Matrix4d);
            ops = VtTokenArray { tk.xformOpTransform };
        }
        PropertyPlan order;
        order.name = UsdGeomTokens->xformOpOrder;
        order.typeName = SdfValueTypeNames->TokenArray;
        order.variability = SdfVariabilityUniform;
        order.source = eGeoUsdSourceStatic;
        order.staticDefault = VtValue(ops);
        addProperty(instancePath, order).partition = pi;
        if (lod) {
            addViewportLod(instancePath, std::string(lod->getString(p.primitives[i])), pi);
        }
    }
}

void
GeoUsdConvert::addViewportLod(const SdfPath& primPath,
                              const std::string& lod,
                              std::int32_t partition)
{
    SdfTokenListOp schemas;
    schemas.SetPrependedItems({ UsdGeomTokens->GeomModelAPI });
    _specs[primPath].set(UsdTokens->apiSchemas, VtValue(schemas));
    const auto uniform = [](const TfToken& name, const SdfValueTypeName& type, VtValue value) {
        PropertyPlan plan;
        plan.name = name;
        plan.typeName = type;
        plan.variability = SdfVariabilityUniform;
        plan.source = eGeoUsdSourceStatic;
        plan.staticDefault = std::move(value);

        return plan;
    };
    addProperty(primPath, uniform(UsdGeomTokens->modelDrawMode, SdfValueTypeNames->Token, VtValue(drawModeForViewportLod(lod)))).partition = partition;
    // Prims without a model kind draw their mode only when asked to.
    addProperty(primPath, uniform(UsdGeomTokens->modelApplyDrawMode, SdfValueTypeNames->Bool, VtValue(true))).partition = partition;
    PropertyPlan primvar;
    primvar.name = TfToken(std::string("primvars:") + kGeoViewportLodAttr);
    primvar.typeName = SdfValueTypeNames->String;
    primvar.interpolation = UsdGeomTokens->constant;
    primvar.source = eGeoUsdSourceStatic;
    primvar.staticDefault = VtValue(lod);
    addProperty(primPath, primvar).partition = partition;
}

void
GeoUsdConvert::finishSpecs()
{
    for (auto& [path, e] : _specs) {
        if (e.prototype >= 0) {
            continue;
        }
        if (!e.primChildren.empty()) {
            e.set(SdfChildrenKeys->PrimChildren, VtValue(e.primChildren));
        }
        if (!e.properties.empty()) {
            e.set(SdfChildrenKeys->PropertyChildren, VtValue(e.properties));
        }
    }
}

const GeoUsdConvert::SpecEntry*
GeoUsdConvert::findEntry(const SdfPath& path) const
{
    const auto it = _specs.find(path);

    return it == _specs.end() ? nullptr : &it->second;
}

const GeoUsdConvert*
GeoUsdConvert::delegateFor(const SpecEntry& entry) const
{
    return _partitions[std::size_t(entry.partition)]->prototypes[std::size_t(entry.prototype)].get();
}

std::vector<SdfPath>
GeoUsdConvert::attributeSubsetPaths() const
{
    std::vector<SdfPath> paths;
    for (const std::unique_ptr<Partition>& p : _partitions) {
        for (const Partition::AttributeSubset& subset : p->attributeSubsets) {
            paths.push_back(p->path.AppendChild(subset.name));
        }
    }
    std::sort(paths.begin(), paths.end());

    return paths;
}

std::size_t
GeoUsdConvert::partitionCount() const
{
    return _partitions.size();
}

const SdfPath&
GeoUsdConvert::partitionPath(std::size_t partition) const
{
    return _partitions.at(partition)->path;
}

const std::vector<std::size_t>&
GeoUsdConvert::partitionPrimitives(std::size_t partition) const
{
    return _partitions.at(partition)->primitives;
}

const std::vector<std::size_t>&
GeoUsdConvert::partitionPoints(std::size_t partition) const
{
    return _partitions.at(partition)->points;
}

const std::vector<std::shared_ptr<const GeoUsdConvert>>&
GeoUsdConvert::partitionPrototypes(std::size_t partition) const
{
    return _partitions.at(partition)->prototypes;
}

float
GeoUsdConvert::partitionWidthPadding(std::size_t partition) const
{
    const Partition& p = *_partitions.at(partition);
    if ((p.kind != eGeoUsdPrimPoints) && !isCurveKind(p.kind)) {
        return 0.f;
    }
    VtValue widths;
    if (!field(p.path.AppendProperty(UsdGeomTokens->widths), SdfFieldKeys->Default, &widths)) {
        return 0.f;
    }

    return geoUsdWidthPadding(widths);
}

GeoUsdPrimKindEnum
GeoUsdConvert::partitionKind(std::size_t partition) const
{
    return _partitions.at(partition)->kind;
}

bool
GeoUsdConvert::isPartitionOverlay(std::size_t partition) const
{
    return _partitions.at(partition)->overlay;
}

bool
GeoUsdConvert::isPartitionBuilt(std::size_t partition) const
{
    const Partition& p = *_partitions.at(partition);
    std::lock_guard<std::mutex> lock(p.mutex);

    return p.values != nullptr;
}

U64
GeoUsdConvert::partitionSignature(std::size_t partition) const
{
    const Partition& p = *_partitions.at(partition);
    {
        std::lock_guard<std::mutex> lock(p.mutex);
        if (p.hasSignature) {
            return p.signature;
        }
    }
    const U64 s = computeSignature(p);
    std::lock_guard<std::mutex> lock(p.mutex);
    p.signature = s;
    p.hasSignature = true;

    return s;
}

std::shared_ptr<const GeoUsdConvert::PartitionPages>
GeoUsdConvert::partitionPages(const Partition& p) const
{
    {
        std::lock_guard<std::mutex> lock(p.mutex);
        if (p.pages) {
            return p.pages;
        }
    }
    const GeoDetail& d = *_detail;
    std::vector<char> vertexMarks, pointMarks;
    const auto mark = [](std::vector<char>& marks, std::size_t page) {
        if (page >= marks.size()) {
            marks.resize(page + 1, 0);
        }
        marks[page] = 1;
    };
    for (std::size_t off : p.points) {
        mark(pointMarks, off >> kGeoPageBits);
    }
    for (std::size_t off : p.primitives) {
        const GeoVertexRange r = d.primitiveVertices(GeoOffset(off));
        if (r.count <= 0) {
            continue;
        }
        const std::size_t last = std::size_t(r.start + r.count - 1) >> kGeoPageBits;
        for (std::size_t page = std::size_t(r.start) >> kGeoPageBits; page <= last; ++page) {
            mark(vertexMarks, page);
        }
        for (GeoOffset v = r.start; v < r.start + r.count; ++v) {
            mark(pointMarks, std::size_t(d.vertexPoint(v)) >> kGeoPageBits);
        }
    }
    const auto marked = [](const std::vector<char>& marks) {
        std::vector<std::size_t> out;
        for (std::size_t i = 0; i < marks.size(); ++i) {
            if (marks[i]) {
                out.push_back(i);
            }
        }

        return out;
    };
    auto pages = std::make_shared<PartitionPages>();
    pages->primitives = pagesOf(p.primitives);
    pages->vertices = marked(vertexMarks);
    pages->points = marked(pointMarks);
    std::lock_guard<std::mutex> lock(p.mutex);
    if (!p.pages) {
        p.pages = pages;
    }

    return p.pages;
}

U64
GeoUsdConvert::computeSignature(const Partition& p) const
{
    const GeoDetail& d = *_detail;
    const std::shared_ptr<const PartitionPages> pages = partitionPages(p);
    Hash64 h;
    h.append(structureSignature(p));
    const GeoTopology& topo = d.topology();
    hashPages(h, topo.primitiveTypeColumn(), pages->primitives);
    hashPages(h, topo.primitiveVertexStartColumn(), pages->primitives);
    hashPages(h, topo.primitiveVertexCountColumn(), pages->primitives);
    hashPages(h, topo.vertexPointColumn(), pages->vertices);
    const std::pair<GeoAttribClassEnum, const std::vector<std::size_t>*> classes[] = {
        { eGeoAttribClassPoint, &pages->points },
        { eGeoAttribClassVertex, &pages->vertices },
        { eGeoAttribClassPrimitive, &pages->primitives },
    };
    for (const auto& [cls, classPages] : classes) {
        for (std::size_t i = 0; i < d.attributeCount(cls); ++i) {
            hashPages(h, d.attribute(cls, i), *classPages);
        }
        if (cls != eGeoAttribClassVertex) {
            for (const std::string& g : d.groupNames(cls)) {
                h.append(d.findGroup(cls, g)->contentHash());
            }
        }
    }
    for (std::size_t i = 0; i < d.attributeCount(eGeoAttribClassDetail); ++i) {
        h.append(d.attribute(eGeoAttribClassDetail, i).contentHash());
    }
    h.computeHash();

    return h.value();
}

U64
GeoUsdConvert::structureSignature(const Partition& p) const
{
    {
        std::lock_guard<std::mutex> lock(p.mutex);
        if (p.hasStructure) {
            return p.structure;
        }
    }
    const GeoDetail& d = *_detail;
    Hash64 h;
    h.append(U64(p.kind));
    h.append(U64(SdfPath::Hash()(p.path)));
    h.append(U64(p.primitives.size()));
    h.append(U64(p.points.size()));
    for (std::size_t off : p.primitives) {
        h.append(U64(off));
    }
    for (std::size_t off : p.points) {
        h.append(U64(off));
    }
    for (GeoAttribClassEnum cls : { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive }) {
        for (std::size_t i = 0; i < d.attributeCount(cls); ++i) {
            const GeoAttribute& a = d.attribute(cls, i);
            h.append(U64(std::hash<std::string>()(a.name())));
            h.append(U64(a.storage()));
            h.append(U64(a.tupleSize()));
            h.append(U64(a.typeInfo()));
            h.append(U64(a.isArray()));
        }
        for (const std::string& g : d.groupNames(cls)) {
            h.append(U64(std::hash<std::string>()(g)));
        }
    }
    for (std::size_t i = 0; i < d.attributeCount(eGeoAttribClassDetail); ++i) {
        h.append(U64(std::hash<std::string>()(d.attribute(eGeoAttribClassDetail, i).name())));
    }
    for (const GeoDetailConstPtr& proto : p.prototypeDetails) {
        h.append(proto ? proto->contentHash() : U64(0));
    }
    if (p.kind == eGeoUsdPrimVolume) {
        // The grid references are indices, unchanged when the grid behind one is replaced.
        for (const GeoVDBGridConstPtr& grid : p.volumeGrids) {
            h.append(grid->contentHash());
        }
        h.append(U64(std::hash<std::string>()(p.volumeFile)));
    }
    if (const GeoUsdInputPrim* input = inputPrim(p.path)) {
        h.append(input->hash);
    }
    h.append(U64(_options.blockRemovedAttributes));
    for (const TfToken& removed : _removedAttributes) {
        h.append(U64(TfToken::HashFunctor()(removed)));
    }
    if (p.kind == eGeoUsdPrimOverride) {
        hashMatrix(h, overrideParent(p));
    } else if (p.kind == eGeoUsdPrimXform || p.kind == eGeoUsdPrimTyped) {
        hashMatrix(h, localParent(p));
    } else if (p.transformOnly) {
        hashMatrix(h, transformOnlyValue(p));
    } else {
        hashMatrix(h, adjustedFrame(p.path));
    }
    hashMatrix(h, p.world);
    hashMatrix(h, p.detailToWorld);
    hashMatrix(h, p.unsourcedToPrim);
    h.append(U64(p.unmoved) | (U64(p.namesSource) << 1) | (U64(placesOwnSource(p)) << 2));
    for (const SdfPath& forced : _options.keptValues) {
        if (forced.GetPrimPath() == p.path) {
            h.append(U64(forced.GetHash()));
        }
    }
    // The options that change what a partition writes without changing its path or data.
    h.append(U64(p.overlay) | (U64(p.transformOnly) << 1) | (U64(p.readFromUsd) << 2) | (U64(_options.adjustTransformsForInputHierarchy) << 3) | (U64(p.editsSource) << 4) | (U64(_options.placeAtSource) << 5));
    h.append(U64(_options.packedUsdPrimitives));
    h.append(U64(_options.topology));
    h.append(U64(_options.bindMaterials));
    h.append(U64(_options.useXformCommonAPI) | (U64(p.subdivision) << 1) | (U64(_options.reversePolygons) << 2) | (U64(_options.setMissingWidths) << 3) | (U64(_options.prefixSubsets) << 4) | (U64(_options.translateUvToSt) << 5) | (U64(_options.polygonsAsSubdivision) << 6) | (U64(_options.setDefaultPrim) << 7));
    h.append(U64(std::hash<double>()(_options.defaultPointWidth)));
    h.append(U64(p.commonTransform));
    for (char common : p.instanceCommon) {
        h.append(U64(common));
    }
    for (const Partition::AttributeSubset& subset : p.attributeSubsets) {
        h.append(U64(TfToken::HashFunctor()(subset.name)));
        h.append(U64(VtValue(subset.indices).GetHash()));
    }
    h.append(U64(TfToken::HashFunctor()(p.primType)));
    h.append(U64(SdfPath::Hash()(p.boundMaterial)));
    for (const Partition::MaterialSubset& subset : p.materialSubsets) {
        h.append(U64(TfToken::HashFunctor()(subset.name)));
        h.append(U64(SdfPath::Hash()(subset.material)));
        h.append(U64(VtValue(subset.indices).GetHash()));
    }
    for (const Partition::MaterialRef& ref : p.materialRefs) {
        h.append(U64(std::hash<std::string>()(ref.file)));
        h.append(U64(SdfPath::Hash()(ref.prim)));
    }
    for (const std::string* pattern : { &_options.attributes, &_options.indexedAttributes, &_options.booleanAttributes, &_options.assetPathAttributes, &_options.relationshipAttributes, &_options.setDefaultValueAttributes, &_options.subdivisionGroup, &_options.constantAttributes, &_options.singleValueAttributes, &_options.subsetAttributes, &_options.subsetGroups, &_options.customAttributes }) {
        h.append(U64(std::hash<std::string>()(*pattern)));
    }
    for (const std::string& name : _options.pathAttributes) {
        h.append(U64(std::hash<std::string>()(name)));
    }
    h.computeHash();
    std::lock_guard<std::mutex> lock(p.mutex);
    p.structure = h.value();
    p.hasStructure = true;

    return p.structure;
}

bool
GeoUsdConvert::samePagedInputs(const GeoUsdConvert& previous,
                               const Partition& old,
                               const Partition& p) const
{
    const GeoDetail& d = *_detail;
    const GeoDetail& od = *previous._detail;
    if (old.primitives != p.primitives || old.points != p.points) {
        return false;
    }
    const std::shared_ptr<const PartitionPages> pages = partitionPages(p);
    if (!(*previous.partitionPages(old) == *pages)) {
        return false;
    }
    const GeoTopology& topo = d.topology();
    const GeoTopology& oldTopo = od.topology();
    if (!samePagesAt(oldTopo.primitiveTypeColumn(), topo.primitiveTypeColumn(), pages->primitives) || !samePagesAt(oldTopo.primitiveVertexStartColumn(), topo.primitiveVertexStartColumn(), pages->primitives) || !samePagesAt(oldTopo.primitiveVertexCountColumn(), topo.primitiveVertexCountColumn(), pages->primitives) || !samePagesAt(oldTopo.vertexPointColumn(), topo.vertexPointColumn(), pages->vertices)) {
        return false;
    }
    const std::vector<std::size_t> detailPages { 0 };
    const std::pair<GeoAttribClassEnum, const std::vector<std::size_t>*> classes[] = {
        { eGeoAttribClassPoint, &pages->points },
        { eGeoAttribClassVertex, &pages->vertices },
        { eGeoAttribClassPrimitive, &pages->primitives },
        { eGeoAttribClassDetail, &detailPages },
    };
    for (const auto& [cls, classPages] : classes) {
        if (od.attributeCount(cls) != d.attributeCount(cls)) {
            return false;
        }
        for (std::size_t i = 0; i < d.attributeCount(cls); ++i) {
            if (!samePagesAt(od.attribute(cls, i), d.attribute(cls, i), *classPages)) {
                return false;
            }
        }
        if (cls == eGeoAttribClassPoint || cls == eGeoAttribClassPrimitive) {
            for (const std::string& g : d.groupNames(cls)) {
                if (!sameGroup(od.findGroup(cls, g), d.findGroup(cls, g))) {
                    return false;
                }
            }
        }
    }

    return true;
}

void
GeoUsdConvert::carryUnchangedValues(const GeoUsdConvert& previous,
                                    const Partition& old,
                                    const GeoUsdValueMap& oldValues,
                                    const Partition& p) const
{
    const GeoDetail& d = *_detail;
    const GeoDetail& od = *previous._detail;
    const std::shared_ptr<const PartitionPages> pages = partitionPages(p);
    auto carried = std::make_shared<GeoUsdValueMap>();
    const auto take = [&](const SdfPath& path) {
        const auto it = oldValues.find(path);
        if (it != oldValues.end()) {
            carried->emplace(path, it->second);
        }
    };
    take(p.path.AppendProperty(UsdGeomTokens->faceVertexIndices));
    take(p.path.AppendProperty(UsdGeomTokens->faceVertexCounts));
    take(p.path.AppendProperty(UsdGeomTokens->curveVertexCounts));
    const bool samePositions = samePagesAt(od.position(), d.position(), pages->points);
    if (samePositions) {
        take(p.path.AppendProperty(UsdGeomTokens->points));
    }
    const std::vector<std::size_t> detailPages { 0 };
    const auto pagesOfClass = [&](GeoAttribClassEnum cls) -> const std::vector<std::size_t>& {
        switch (cls) {
        case eGeoAttribClassPoint:
            return pages->points;
        case eGeoAttribClassVertex:
            return pages->vertices;
        case eGeoAttribClassPrimitive:
            return pages->primitives;
        case eGeoAttribClassDetail:
            break;
        }

        return detailPages;
    };
    const auto samePlan = [](const PropertyPlan& a, const PropertyPlan& b) {
        return a.typeName == b.typeName && a.variability == b.variability && a.interpolation == b.interpolation && a.elementSize == b.elementSize && a.source == b.source && a.cls == b.cls && a.attribute == b.attribute && a.type == b.type && a.toTexCoord2 == b.toTexCoord2 && a.toFloat32 == b.toFloat32 && a.radiusToWidth == b.radiusToWidth && a.dictJson == b.dictJson && a.staticDefault == b.staticDefault && a.relationship == b.relationship && a.targets == b.targets && a.asset == b.asset && a.boolean == b.boolean && a.indexed == b.indexed && a.isIndices == b.isIndices && a.defaultOnly == b.defaultOnly && a.firstOnly == b.firstOnly && a.singleValue == b.singleValue && a.custom == b.custom && a.coarseClass == b.coarseClass;
    };
    for (const PropertyPlan& plan : p.properties) {
        const auto before = std::find_if(old.properties.begin(), old.properties.end(), [&](const PropertyPlan& o) {
            return o.name == plan.name;
        });
        if (before == old.properties.end() || !samePlan(*before, plan)) {
            continue;
        }
        const SdfPath path = p.path.AppendProperty(plan.name);
        if (plan.source == eGeoUsdSourceGroup) {
            if (sameGroup(od.findGroup(plan.cls, plan.attribute), d.findGroup(plan.cls, plan.attribute))) {
                take(path);
            }
            continue;
        }
        if (plan.source != eGeoUsdSourceAttribute || plan.relationship || plan.isIndices) {
            continue;
        }
        const GeoAttribute* a = od.findAttribute(plan.cls, plan.attribute);
        const GeoAttribute* b = d.findAttribute(plan.cls, plan.attribute);
        if (a && b && samePagesAt(*a, *b, pagesOfClass(plan.cls))) {
            take(path);
            take(p.path.AppendProperty(TfToken(plan.name.GetString() + ":indices")));
        }
    }
    for (const auto& [name, groupName] : p.subsets) {
        if (sameGroup(od.findGroup(eGeoAttribClassPrimitive, groupName), d.findGroup(eGeoAttribClassPrimitive, groupName))) {
            take(p.path.AppendChild(name).AppendProperty(UsdGeomTokens->indices));
        }
    }
    // The extent of points and curves depends on their widths.
    bool sameWidths = true;
    if (p.kind == eGeoUsdPrimPoints || isCurveKind(p.kind)) {
        for (const PropertyPlan& plan : p.properties) {
            if (plan.name == UsdGeomTokens->widths && plan.source == eGeoUsdSourceAttribute && !carried->count(p.path.AppendProperty(plan.name))) {
                sameWidths = false;
            }
        }
    }
    if (samePositions && sameWidths) {
        take(p.path.AppendProperty(UsdGeomTokens->extent));
    }
    std::shared_ptr<const std::vector<std::size_t>> meshPoints;
    {
        std::lock_guard<std::mutex> lock(old.mutex);
        meshPoints = old.meshPoints;
    }
    std::lock_guard<std::mutex> lock(p.mutex);
    p.carried = carried;
    if (!p.meshPoints) {
        p.meshPoints = meshPoints;
    }
}

std::size_t
GeoUsdConvert::adoptUnchangedPartitions(const GeoUsdConvert& previous)
{
    std::map<SdfPath, std::size_t> before;
    for (std::size_t i = 0; i < previous._partitions.size(); ++i) {
        before.emplace(previous._partitions[i]->path, i);
    }
    // Compared once for all partitions: with the same topology, a partition over the same
    // primitives and points reads the same pages and USD points as its predecessor.
    bool sameTopology = true;
    {
        const std::array<const GeoAttribute*, 5> now = _detail->topology().columns();
        const std::array<const GeoAttribute*, 5> then = previous._detail->topology().columns();
        for (std::size_t k = 0; k < now.size() && sameTopology; ++k) {
            sameTopology = sameColumn(*then[k], *now[k]);
        }
    }
    std::size_t adopted = 0;
    for (std::size_t i = 0; i < _partitions.size(); ++i) {
        Partition& p = *_partitions[i];
        const auto it = before.find(p.path);
        if (it == before.end()) {
            continue;
        }
        const Partition& old = *previous._partitions[it->second];
        if (old.kind != p.kind || old.prototypes.size() != p.prototypes.size()) {
            continue;
        }
        std::shared_ptr<const GeoUsdValueMap> values;
        {
            std::lock_guard<std::mutex> lock(old.mutex);
            values = old.values;
        }
        if (!values || previous.structureSignature(old) != structureSignature(p)) {
            continue;
        }
        const bool sameElements = sameTopology && old.primitives == p.primitives && old.points == p.points;
        if (sameElements) {
            const std::shared_ptr<const PartitionPages> pages = previous.partitionPages(old);
            std::lock_guard<std::mutex> lock(p.mutex);
            if (!p.pages) {
                p.pages = pages;
            }
        }
        if (samePagedInputs(previous, old, p)) {
            std::shared_ptr<const std::vector<std::size_t>> meshPoints;
            bool hasSignature = false;
            U64 signature = 0;
            {
                std::lock_guard<std::mutex> lock(old.mutex);
                meshPoints = old.meshPoints;
                hasSignature = old.hasSignature;
                signature = old.signature;
            }
            std::lock_guard<std::mutex> lock(p.mutex);
            p.values = values;
            p.prototypes = old.prototypes;
            p.meshPoints = meshPoints;
            if (hasSignature) {
                p.signature = signature;
                p.hasSignature = true;
            }
            ++adopted;
            continue;
        }
        // Placed at its source, a value also depends on per-element frames read from other attributes.
        const bool bulk = p.kind == eGeoUsdPrimMesh || p.kind == eGeoUsdPrimPoints || isCurveKind(p.kind);
        if (sameElements && bulk && !p.transformOnly && !_options.placeAtSource) {
            carryUnchangedValues(previous, old, *values, p);
        }
    }

    return adopted;
}

std::shared_ptr<const GeoUsdValueMap>
GeoUsdConvert::partitionValues(std::size_t partition) const
{
    const Partition& p = *_partitions[partition];
    std::lock_guard<std::mutex> lock(p.mutex);
    if (!p.values) {
        auto values = std::make_shared<GeoUsdValueMap>();
        buildValues(p, *values);
        p.values = values;
        p.carried.reset();
    }

    return p.values;
}

GeoUsdConvert::ElementValues
GeoUsdConvert::partitionElementValues(std::size_t partition,
                                      GeoAttribClassEnum cls,
                                      std::span<const GfVec3f> values) const
{
    ElementValues out;
    const Partition& p = *_partitions[partition];
    const bool curves = isCurveKind(p.kind);
    if (p.transformOnly || !(p.kind == eGeoUsdPrimMesh || curves || p.kind == eGeoUsdPrimPoints)) {
        return out;
    }
    if (p.kind == eGeoUsdPrimPoints && (cls == eGeoAttribClassVertex || cls == eGeoAttribClassPrimitive)) {
        return out;
    }
    const GeoDetail& d = *_detail;
    if (cls == eGeoAttribClassDetail) {
        out.values = VtVec3fArray(1, values.empty() ? GfVec3f(0.f) : values[0]);
        out.interpolation = UsdGeomTokens->constant;

        return out;
    }

    // The ramp's colours are dense, the partition's lists hold offsets.
    const auto gather = [&](GeoAttribClassEnum elemCls, const std::size_t* offsets, std::size_t count) {
        const GeoIndexMap& map = d.indexMap(elemCls);
        const bool trivial = map.isTrivial();
        out.values.resize(count);
        GfVec3f* dst = out.values.data();
        constexpr std::size_t kChunk = 4096;
        geoParallelFor((count + kChunk - 1) / kChunk, [&](std::size_t chunk) {
            const std::size_t end = std::min(count, (chunk + 1) * kChunk);
            for (std::size_t i = chunk * kChunk; i < end; ++i) {
                const GeoIndex index = trivial ? GeoIndex(offsets[i]) : map.indexFromOffset(GeoOffset(offsets[i]));
                dst[i] = (index >= 0 && std::size_t(index) < values.size()) ? values[std::size_t(index)] : GfVec3f(0.f);
            }
        },
                       2);
    };

    if (cls == eGeoAttribClassPrimitive) {
        gather(eGeoAttribClassPrimitive, p.primitives.data(), p.primitives.size());
        out.interpolation = UsdGeomTokens->uniform;

        return out;
    }
    if (p.kind == eGeoUsdPrimPoints) {
        gather(eGeoAttribClassPoint, p.points.data(), p.points.size());
        out.interpolation = UsdGeomTokens->vertex;

        return out;
    }

    // The same vertex walk as buildValues(): primitives in prim order, a mesh's reversed when polygons are.
    std::vector<std::size_t> vertices;
    const bool reverse = _options.reversePolygons && p.kind == eGeoUsdPrimMesh;
    for (std::size_t off : p.primitives) {
        const GeoVertexRange r = d.primitiveVertices(GeoOffset(off));
        for (GeoOffset v = r.start; v < r.start + r.count; ++v) {
            vertices.push_back(std::size_t(v));
        }
        if (reverse) {
            std::reverse(vertices.end() - std::ptrdiff_t(r.count), vertices.end());
        }
    }
    if (cls == eGeoAttribClassVertex) {
        gather(eGeoAttribClassVertex, vertices.data(), vertices.size());
        out.interpolation = curves ? UsdGeomTokens->vertex : UsdGeomTokens->faceVarying;

        return out;
    }

    // Point class: curves have one USD point per vertex; a mesh one per distinct point it uses, sorted.
    std::vector<std::size_t> points;
    std::shared_ptr<const std::vector<std::size_t>> meshPoints;
    if (p.kind == eGeoUsdPrimMesh) {
        std::lock_guard<std::mutex> lock(p.mutex);
        meshPoints = p.meshPoints;
    }
    if (!meshPoints) {
        points.resize(vertices.size());
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            points[i] = std::size_t(d.vertexPoint(GeoOffset(vertices[i])));
        }
        if (!curves) {
            std::sort(points.begin(), points.end());
            points.erase(std::unique(points.begin(), points.end()), points.end());
        }
    }
    const std::vector<std::size_t>& elems = meshPoints ? *meshPoints : points;
    gather(eGeoAttribClassPoint, elems.data(), elems.size());
    out.interpolation = UsdGeomTokens->vertex;

    return out;
}

void
GeoUsdConvert::buildValues(const Partition& p,
                           GeoUsdValueMap& values,
                           std::unordered_map<TfToken, std::vector<double>, TfToken::HashFunctor>* magnitudes) const
{
    const GeoDetail& d = *_detail;

    if (p.kind == eGeoUsdPrimXform || p.kind == eGeoUsdPrimTyped || p.transformOnly) {
        setTransformValues(values, p.path, ownTransform(p), p.commonTransform);

        return;
    }
    if (p.kind == eGeoUsdPrimVolume) {
        if (placesOwnSource(p)) {
            setTransformValues(values, p.path, ownTransform(p), false);
        }
        GfRange3d range;
        for (const GeoVDBGridConstPtr& grid : p.volumeGrids) {
            const GeoBounds b = geoVDBGridBounds(*grid->grid());
            if (!(b == GeoBounds())) {
                range.UnionWith(GfRange3d(GfVec3d(b.min[0], b.min[1], b.min[2]), GfVec3d(b.max[0], b.max[1], b.max[2])));
            }
        }
        VtVec3fArray extent(2, GfVec3f(0.f));
        if (!range.IsEmpty()) {
            extent[0] = GfVec3f(range.GetMin());
            extent[1] = GfVec3f(range.GetMax());
        }
        values[p.path.AppendProperty(UsdGeomTokens->extent)] = VtValue(extent);
        if (!p.volumeFile.empty()) {
            for (const SdfPath& field : p.fieldPrims) {
                values[field.AppendProperty(UsdVolTokens->filePath)] = VtValue(SdfAssetPath(p.volumeFile));
            }
        }

        return;
    }
    if (p.kind == eGeoUsdPrimNativeInstances || p.kind == eGeoUsdPrimInstancer) {
        const GfMatrix4d frame = adjustedFrame(p.path);
        if (p.kind == eGeoUsdPrimNativeInstances) {
            for (std::size_t i = 0; i < p.primitives.size(); ++i) {
                const SdfPath instancePath = p.path.AppendChild(TfToken("instance_" + std::to_string(i)));
                const GfMatrix4d world = geoUsdMatrix(geoPackedTransform(d, GeoOffset(p.primitives[i])));
                setTransformValues(values, instancePath, relativeTo(world * p.detailToWorld, frame), i < p.instanceCommon.size() && p.instanceCommon[i]);
            }

            return;
        }
        const std::size_t n = p.primitives.size();
        VtIntArray protoIndices(n);
        VtVec3fArray positions(n);
        VtQuathArray orientations(n);
        VtVec3fArray scales(n);
        for (std::size_t i = 0; i < n; ++i) {
            const GfMatrix4d m = relativeTo(geoUsdMatrix(geoPackedTransform(d, GeoOffset(p.primitives[i]))) * p.detailToWorld, frame);
            protoIndices[i] = p.instancePrototype[i];
            decomposeInstance(m, &scales[i], &orientations[i], &positions[i]);
        }
        values[p.path.AppendProperty(UsdGeomTokens->protoIndices)] = VtValue(protoIndices);
        values[p.path.AppendProperty(UsdGeomTokens->positions)] = VtValue(positions);
        values[p.path.AppendProperty(UsdGeomTokens->orientations)] = VtValue(orientations);
        values[p.path.AppendProperty(UsdGeomTokens->scales)] = VtValue(scales);

        return;
    }

    std::vector<std::size_t> vertices;
    // The offset behind each USD point.
    std::vector<std::size_t> pointElems;
    // The distinct matrices carrying detail-space values into the prim's space, and which of them
    // each primitive, vertex and USD point takes; empty when nothing is carried.
    std::vector<GfMatrix4d> frames;
    std::vector<std::uint32_t> primitiveFrame;
    std::vector<std::uint32_t> vertexFrame;
    std::vector<std::uint32_t> pointFrame;
    const auto frameIndex = [&](const GfMatrix4d& m) {
        // The primitives of one prim are contiguous and share a matrix.
        if (frames.empty() || frames.back() != m) {
            frames.push_back(m);
        }

        return std::uint32_t(frames.size() - 1);
    };
    const GeoUsdValueMap* carried = magnitudes ? nullptr : p.carried.get();
    const auto carry = [&](const SdfPath& path) {
        if (!carried) {
            return false;
        }
        const auto it = carried->find(path);
        if (it == carried->end()) {
            return false;
        }
        values[path] = it->second;

        return true;
    };
    const std::vector<std::size_t>* pointList = &pointElems;
    std::shared_ptr<const std::vector<std::size_t>> keptPoints;
    // Left empty when points and extent are carried: the carried extent is only kept with
    // unchanged widths, so it already includes them.
    VtVec3fArray points;
    if (p.kind == eGeoUsdPrimOverride) {
        if (!p.unmoved) {
            setTransformValues(values, p.path, ownTransform(p), p.commonTransform);
        }
        if (_options.packedUsdPrimitives != eGeoUsdPackedUsdOverlayTransformsAndAttributes) {
            return;
        }
        const GeoVertexRange r = d.primitiveVertices(GeoOffset(p.primitives.front()));
        if (r.count > 0) {
            pointElems.push_back(std::size_t(d.vertexPoint(r.start)));
        }
    } else {
        if (placesOwnSource(p)) {
            setTransformValues(values, p.path, ownTransform(p), false);
        }
        const SdfPath indicesPath = p.path.AppendProperty(UsdGeomTokens->faceVertexIndices);
        const SdfPath countsPath = p.path.AppendProperty(p.kind == eGeoUsdPrimMesh ? UsdGeomTokens->faceVertexCounts : UsdGeomTokens->curveVertexCounts);
        const std::vector<std::size_t>* meshPoints = (carried && p.kind == eGeoUsdPrimMesh && carried->count(indicesPath)) ? p.meshPoints.get() : nullptr;
        // The per-vertex walk is skipped when everything it feeds is carried over.
        bool needVertices = !carried || isCurveKind(p.kind) || (p.kind == eGeoUsdPrimMesh && (!meshPoints || !carried->count(countsPath)));
        for (std::size_t i = 0; i < p.properties.size() && !needVertices; ++i) {
            const PropertyPlan& plan = p.properties[i];
            const bool built = plan.source == eGeoUsdSourceGroup || (plan.source == eGeoUsdSourceAttribute && !plan.relationship && !plan.isIndices);
            needVertices = built && plan.cls == eGeoAttribClassVertex && !carried->count(p.path.AppendProperty(plan.name));
        }
        VtIntArray counts;
        const bool reverse = _options.reversePolygons && p.kind == eGeoUsdPrimMesh;
        if (needVertices) {
            primitiveFrame.reserve(p.primitives.size());
            for (std::size_t off : p.primitives) {
                const GeoVertexRange r = d.primitiveVertices(GeoOffset(off));
                counts.push_back(int(r.count));
                primitiveFrame.push_back(frameIndex(toPrimSpace(p, eGeoAttribClassPrimitive, off)));
                vertexFrame.insert(vertexFrame.end(), std::size_t(r.count), primitiveFrame.back());
                for (GeoOffset v = r.start; v < r.start + r.count; ++v) {
                    vertices.push_back(std::size_t(v));
                }
                if (reverse) {
                    std::reverse(vertices.end() - std::ptrdiff_t(r.count), vertices.end());
                }
            }
        }

        if (p.kind == eGeoUsdPrimPoints) {
            pointElems = p.points;
            pointFrame.reserve(pointElems.size());
            for (std::size_t off : pointElems) {
                pointFrame.push_back(frameIndex(toPrimSpace(p, eGeoAttribClassPoint, off)));
            }
        } else if (isCurveKind(p.kind)) {
            pointElems.reserve(vertices.size());
            for (std::size_t v : vertices) {
                pointElems.push_back(std::size_t(d.vertexPoint(GeoOffset(v))));
            }
            pointFrame = vertexFrame;
        } else if (meshPoints) {
            pointList = meshPoints;
            carry(indicesPath);
        } else {
            pointElems.reserve(vertices.size());
            for (std::size_t v : vertices) {
                pointElems.push_back(std::size_t(d.vertexPoint(GeoOffset(v))));
            }
            std::sort(pointElems.begin(), pointElems.end());
            pointElems.erase(std::unique(pointElems.begin(), pointElems.end()), pointElems.end());
            VtIntArray indices(vertices.size());
            // A point shared by primitives of different prims follows the first of them.
            pointFrame.assign(pointElems.size(), std::numeric_limits<std::uint32_t>::max());
            for (std::size_t i = 0; i < vertices.size(); ++i) {
                const std::size_t pt = std::size_t(d.vertexPoint(GeoOffset(vertices[i])));
                indices[i] = int(std::lower_bound(pointElems.begin(), pointElems.end(), pt) - pointElems.begin());
                std::uint32_t& owner = pointFrame[std::size_t(indices[i])];
                if (owner == std::numeric_limits<std::uint32_t>::max()) {
                    owner = vertexFrame[i];
                }
            }
            values[indicesPath] = VtValue(indices);
            if (!magnitudes) {
                keptPoints = std::make_shared<const std::vector<std::size_t>>(std::move(pointElems));
                p.meshPoints = keptPoints;
                pointList = keptPoints.get();
            }
        }
        if ((frames.size() == 1) && (frames.front() == GfMatrix4d(1.))) {
            frames.clear();
        }

        const SdfPath pointsPath = p.path.AppendProperty(UsdGeomTokens->points);
        const SdfPath extentPath = p.path.AppendProperty(UsdGeomTokens->extent);
        if (!(carry(pointsPath) && carry(extentPath))) {
            const std::vector<std::size_t>& elems = *pointList;
            if (frames.empty() && !magnitudes) {
                points = gatherPositions(d, elems);
            } else {
                points.resize(elems.size());
                std::vector<double>* lengths = magnitudes ? &(*magnitudes)[UsdGeomTokens->points] : nullptr;
                if (lengths) {
                    lengths->resize(elems.size());
                }
                const std::vector<GfVec3d> detailPoints = gatherPositionsDouble(d, elems);
                for (std::size_t i = 0; i < elems.size(); ++i) {
                    GfVec3d q = detailPoints[i];
                    if (lengths) {
                        (*lengths)[i] = q.GetLength();
                    }
                    if (!frames.empty()) {
                        q = frames[pointFrame[i]].Transform(q);
                    }
                    points[i] = GfVec3f(q);
                }
            }
            values[pointsPath] = VtValue(points);
            values[extentPath] = VtValue(extentOf(points));
        }
        if ((p.kind == eGeoUsdPrimMesh || isCurveKind(p.kind)) && !carry(countsPath)) {
            values[countsPath] = VtValue(counts);
        }
    }

    const std::vector<std::size_t> detailElems { 0 };
    auto elementsOf = [&](GeoAttribClassEnum cls, const TfToken& interpolation) -> const std::vector<std::size_t>& {
        switch (cls) {
        case eGeoAttribClassPoint:
            return *pointList;
        case eGeoAttribClassVertex:
            // Curves carry vertex attributes per USD point, which is per vertex.
            (void)interpolation;
            return vertices;
        case eGeoAttribClassPrimitive:
            return p.primitives;
        case eGeoAttribClassDetail:
            break;
        }

        return detailElems;
    };
    std::unordered_map<std::size_t, std::size_t> vertexOfPoint;
    const auto coarseElementsOf = [&](const PropertyPlan& plan) {
        std::vector<std::size_t> out;
        const auto asClass = [&](GeoOffset v) {
            return plan.cls == eGeoAttribClassVertex ? std::size_t(v) : std::size_t(d.vertexPoint(v));
        };
        if (*plan.coarseClass == eGeoAttribClassPrimitive) {
            out.reserve(p.primitives.size());
            for (std::size_t off : p.primitives) {
                out.push_back(asClass(d.primitiveVertices(GeoOffset(off)).start));
            }

            return out;
        }
        if (vertexOfPoint.empty()) {
            for (std::size_t off : p.primitives) {
                const GeoVertexRange r = d.primitiveVertices(GeoOffset(off));
                for (GeoOffset v = r.start; v < r.start + r.count; ++v) {
                    vertexOfPoint.emplace(std::size_t(d.vertexPoint(v)), std::size_t(v));
                }
            }
        }
        out.reserve(pointList->size());
        for (std::size_t point : *pointList) {
            const auto it = vertexOfPoint.find(point);
            out.push_back(it == vertexOfPoint.end() ? point : asClass(GeoOffset(it->second)));
        }

        return out;
    };

    for (const PropertyPlan& plan : p.properties) {
        const SdfPath path = p.path.AppendProperty(plan.name);
        if (carry(path)) {
            carry(p.path.AppendProperty(TfToken(plan.name.GetString() + ":indices")));
            continue;
        }
        if (plan.source == eGeoUsdSourceGroup) {
            const GeoElementGroup* group = d.findGroup(plan.cls, plan.attribute);
            const std::vector<std::size_t>& elems = elementsOf(plan.cls, plan.interpolation);
            VtBoolArray flags(elems.size());
            for (std::size_t i = 0; i < elems.size(); ++i) {
                flags[i] = group && group->contains(GeoOffset(elems[i]));
            }
            values[path] = VtValue(flags);
            continue;
        }
        if (plan.source != eGeoUsdSourceAttribute || plan.relationship || plan.isIndices) {
            continue;
        }
        const GeoAttribute* a = d.findAttribute(plan.cls, plan.attribute);
        if (!a) {
            continue;
        }
        const std::vector<std::size_t> coarse = plan.coarseClass ? coarseElementsOf(plan) : std::vector<std::size_t>();
        const std::vector<std::size_t>& all = plan.coarseClass ? coarse : elementsOf(plan.cls, plan.interpolation);
        const std::vector<std::size_t> first(all.begin(), all.begin() + std::ptrdiff_t(std::min<std::size_t>(all.size(), 1)));
        const std::vector<std::size_t>& elems = plan.firstOnly ? first : all;
        const SdfPath indicesPath = p.path.AppendProperty(TfToken(plan.name.GetString() + ":indices"));
        if (a->storage() == eGeoStorageDict) {
            std::unordered_map<const GeoDict*, std::string> cache;
            VtStringArray json(elems.size());
            for (std::size_t i = 0; i < elems.size(); ++i) {
                const GeoDictConstPtr dict = a->getDict(elems[i]);
                auto it = cache.find(dict.get());
                if (it == cache.end()) {
                    std::string text = "{}";
                    try {
                        text = geoDictToJson(*dict);
                    } catch (const std::invalid_argument& e) {
                        TF_WARN("The dict attribute %s holds a value JSON cannot represent: %s", plan.attribute.c_str(), e.what());
                    }
                    it = cache.emplace(dict.get(), std::move(text)).first;
                }
                json[i] = it->second;
            }
            values[path] = VtValue(json);
            continue;
        }
        if (a->storage() == eGeoStorageString) {
            std::vector<std::string> strings(elems.size());
            for (std::size_t i = 0; i < elems.size(); ++i) {
                strings[i] = std::string(a->getString(elems[i]));
            }
            if (plan.indexed) {
                std::unordered_map<std::string, int> seen;
                std::vector<std::string> distinct;
                VtIntArray indices(strings.size());
                for (std::size_t i = 0; i < strings.size(); ++i) {
                    const auto inserted = seen.emplace(strings[i], int(distinct.size()));
                    if (inserted.second) {
                        distinct.push_back(strings[i]);
                    }
                    indices[i] = inserted.first->second;
                }
                strings = std::move(distinct);
                values[indicesPath] = VtValue(indices);
            }
            if (plan.singleValue) {
                if (!strings.empty()) {
                    values[path] = plan.asset ? VtValue(SdfAssetPath(strings.front())) : VtValue(strings.front());
                }
            } else if (plan.asset) {
                VtArray<SdfAssetPath> assets(strings.size());
                for (std::size_t i = 0; i < strings.size(); ++i) {
                    assets[i] = SdfAssetPath(strings[i]);
                }
                values[path] = VtValue(assets);
            } else {
                VtStringArray out(strings.size());
                for (std::size_t i = 0; i < strings.size(); ++i) {
                    out[i] = strings[i];
                }
                values[path] = VtValue(out);
            }
            continue;
        }
        std::vector<std::uint64_t> flat = gatherComponents(*a, elems);
        const std::size_t tuple = std::size_t(a->tupleSize());
        if (plan.radiusToWidth) {
            VtFloatArray widths(elems.size());
            if (a->storage() == eGeoStorageFloat64) {
                const double* src = reinterpret_cast<const double*>(flat.data());
                for (std::size_t i = 0; i < elems.size(); ++i) {
                    widths[i] = float(2. * src[i]);
                }
            } else {
                const float* src = reinterpret_cast<const float*>(flat.data());
                for (std::size_t i = 0; i < elems.size(); ++i) {
                    widths[i] = 2.f * src[i];
                }
            }
            values[path] = VtValue(widths);
            continue;
        }
        // The distinct blocks among the elements, in the order they first appear, and each
        // element's block; the blocks replace flat.
        const auto indexBlocks = [&](std::size_t blockBytes) {
            const char* bytes = reinterpret_cast<const char*>(flat.data());
            std::unordered_map<std::string_view, int> seen;
            std::vector<std::size_t> firsts;
            VtIntArray indices(elems.size());
            for (std::size_t i = 0; i < elems.size(); ++i) {
                const auto inserted = seen.emplace(std::string_view(bytes + i * blockBytes, blockBytes), int(firsts.size()));
                if (inserted.second) {
                    firsts.push_back(i);
                }
                indices[i] = inserted.first->second;
            }
            std::vector<std::uint64_t> distinct((firsts.size() * blockBytes + 7) / 8, 0);
            for (std::size_t k = 0; k < firsts.size(); ++k) {
                std::memcpy(reinterpret_cast<char*>(distinct.data()) + k * blockBytes, bytes + firsts[k] * blockBytes, blockBytes);
            }
            flat = std::move(distinct);
            values[indicesPath] = VtValue(indices);

            return firsts.size();
        };
        if (plan.boolean) {
            VtBoolArray flags(elems.size());
            for (std::size_t i = 0; i < elems.size(); ++i) {
                switch (a->storage()) {
                case eGeoStorageInt32:
                    flags[i] = reinterpret_cast<const std::int32_t*>(flat.data())[i] != 0;
                    break;
                case eGeoStorageInt64:
                    flags[i] = reinterpret_cast<const std::int64_t*>(flat.data())[i] != 0;
                    break;
                case eGeoStorageFloat32:
                    flags[i] = reinterpret_cast<const float*>(flat.data())[i] != 0.f;
                    break;
                case eGeoStorageFloat64:
                    flags[i] = reinterpret_cast<const double*>(flat.data())[i] != 0.;
                    break;
                case eGeoStorageDict:
                case eGeoStorageString:
                    break;
                }
            }
            if (plan.indexed) {
                std::vector<std::uint64_t> bytes((flags.size() + 7) / 8, 0);
                for (std::size_t i = 0; i < flags.size(); ++i) {
                    reinterpret_cast<char*>(bytes.data())[i] = flags[i] ? 1 : 0;
                }
                flat = std::move(bytes);
                const std::size_t distinct = indexBlocks(1);
                flags = VtBoolArray(distinct);
                for (std::size_t i = 0; i < distinct; ++i) {
                    flags[i] = reinterpret_cast<const char*>(flat.data())[i] != 0;
                }
            }
            if (!plan.singleValue) {
                values[path] = VtValue(flags);
            } else if (!flags.empty()) {
                values[path] = VtValue(bool(flags[0]));
            }
            continue;
        }
        if (!plan.toTexCoord2 && (plan.elementSize <= 1) && (tuple == 3) && isDirection(plan.type->typeInfo)) {
            if (magnitudes) {
                std::vector<double>& lengths = (*magnitudes)[plan.name];
                lengths.resize(elems.size());
                for (std::size_t i = 0; i < elems.size(); ++i) {
                    lengths[i] = directionLength(flat.data(), a->storage(), i);
                }
            }
            if (!frames.empty()) {
                const std::vector<std::uint32_t>* owners = nullptr;
                switch (plan.coarseClass ? *plan.coarseClass : plan.cls) {
                case eGeoAttribClassPoint:
                    owners = &pointFrame;
                    break;
                case eGeoAttribClassVertex:
                    owners = &vertexFrame;
                    break;
                case eGeoAttribClassPrimitive:
                    owners = &primitiveFrame;
                    break;
                case eGeoAttribClassDetail:
                    break;
                }
                const std::size_t scalarBytes = storageBytes(a->storage());
                // Runs of elements sharing a matrix are carried together.
                std::size_t i = 0;
                while (i < elems.size()) {
                    const std::uint32_t frame = (owners && (i < owners->size())) ? (*owners)[i] : 0;
                    std::size_t end = i + 1;
                    while ((end < elems.size()) && owners && (end < owners->size()) && ((*owners)[end] == frame)) {
                        ++end;
                    }
                    carryDirections(reinterpret_cast<char*>(flat.data()) + i * 3 * scalarBytes, a->storage(), end - i, directionMatrix(frames[frame], plan.type->typeInfo), plan.type->typeInfo);
                    i = end;
                }
            }
        }
        if (plan.toFloat32) {
            const double* src = reinterpret_cast<const double*>(flat.data());
            if (tuple == 3) {
                VtVec3fArray narrowed(elems.size());
                for (std::size_t i = 0; i < elems.size(); ++i) {
                    narrowed[i] = GfVec3f(float(src[i * 3]), float(src[i * 3 + 1]), float(src[i * 3 + 2]));
                }
                values[path] = VtValue(narrowed);
                continue;
            }
            VtFloatArray narrowed(elems.size());
            for (std::size_t i = 0; i < elems.size(); ++i) {
                narrowed[i] = float(src[i]);
            }
            values[path] = VtValue(narrowed);
            continue;
        }
        if (plan.toTexCoord2) {
            float* f = reinterpret_cast<float*>(flat.data());
            for (std::size_t i = 0; i < elems.size(); ++i) {
                f[i * 2] = f[i * tuple];
                f[i * 2 + 1] = f[i * tuple + 1];
            }
        }
        if (plan.type->typeInfo == eGeoTypeInfoMatrix && plan.type->tupleSize == 16) {
            double* m = reinterpret_cast<double*>(flat.data());
            for (std::size_t i = 0; i < elems.size(); ++i) {
                transpose16(m + i * 16);
            }
        }
        const std::size_t elementScalars = plan.toTexCoord2 ? 2 : tuple;
        std::size_t distinctElements = elems.size();
        if (plan.indexed) {
            distinctElements = indexBlocks(elementScalars * storageBytes(a->storage()));
        }
        const std::size_t scalars = distinctElements * elementScalars;
        const std::size_t count = scalars * storageBytes(a->storage()) / plan.type->elementBytes;
        if (!plan.singleValue) {
            values[path] = plan.type->pack(flat.data(), count);
        } else if (count > 0) {
            values[path] = plan.type->packOne(flat.data());
        }
    }

    if (p.kind == eGeoUsdPrimPoints || isCurveKind(p.kind)) {
        // The extent includes each point's own half width, exactly as USD computes it.
        const auto widthsIt = values.find(p.path.AppendProperty(UsdGeomTokens->widths));
        VtFloatArray widths;
        bool haveWidths = false;
        if (widthsIt != values.end() && widthsIt->second.IsHolding<VtFloatArray>()) {
            widths = widthsIt->second.UncheckedGet<VtFloatArray>();
            haveWidths = true;
        } else {
            // Without a widths attribute the static default width is what gets written.
            for (const PropertyPlan& plan : p.properties) {
                if (plan.name == UsdGeomTokens->widths && plan.source == eGeoUsdSourceStatic && plan.staticDefault.IsHolding<VtFloatArray>()) {
                    widths = plan.staticDefault.UncheckedGet<VtFloatArray>();
                    haveWidths = true;
                    break;
                }
            }
        }
        if (!points.empty() && haveWidths) {
            if (widths.size() == 1 && points.size() > 1) {
                widths = VtFloatArray(points.size(), widths[0]);
            }
            VtVec3fArray extent;
            const bool ok = p.kind == eGeoUsdPrimPoints ? UsdGeomPoints::ComputeExtent(points, widths, &extent)
                                                        : UsdGeomCurves::ComputeExtent(points, widths, &extent);
            if (ok) {
                values[p.path.AppendProperty(UsdGeomTokens->extent)] = VtValue(extent);
            }
        }
    }

    for (const auto& [name, groupName] : p.subsets) {
        const SdfPath subsetPath = p.path.AppendChild(name).AppendProperty(UsdGeomTokens->indices);
        if (carry(subsetPath)) {
            continue;
        }
        const GeoElementGroup* group = d.findGroup(eGeoAttribClassPrimitive, groupName);
        VtIntArray indices;
        for (std::size_t i = 0; i < p.primitives.size(); ++i) {
            if (group && group->contains(GeoOffset(p.primitives[i]))) {
                indices.push_back(int(i));
            }
        }
        values[subsetPath] = VtValue(indices);
    }
}

int
GeoUsdConvert::specPartition(const SdfPath& path) const
{
    const SpecEntry* e = findEntry(path);

    return e ? int(e->partition) : -1;
}

const GeoUsdConvert*
GeoUsdConvert::specOwner(const SdfPath& path) const
{
    const SpecEntry* e = findEntry(path);
    if (!e) {
        return nullptr;
    }

    return e->prototype >= 0 ? delegateFor(*e)->specOwner(path) : this;
}

bool
GeoUsdConvert::hasSpec(const SdfPath& path) const
{
    return findEntry(path) != nullptr;
}

SdfSpecType
GeoUsdConvert::specType(const SdfPath& path) const
{
    const SpecEntry* e = findEntry(path);

    return e ? e->type : SdfSpecTypeUnknown;
}

bool
GeoUsdConvert::field(const SdfPath& path,
                     const TfToken& fieldName,
                     VtValue* value) const
{
    const SpecEntry* e = findEntry(path);
    if (!e) {
        return false;
    }
    if (e->prototype >= 0) {
        return delegateFor(*e)->field(path, fieldName, value);
    }
    if (const VtValue* v = e->get(fieldName)) {
        if (value) {
            *value = *v;
        }

        return true;
    }
    if (!e->lazyDefault || fieldName != SdfFieldKeys->Default) {
        return false;
    }
    const std::shared_ptr<const GeoUsdValueMap> values = partitionValues(std::size_t(e->partition));
    const auto it = values->find(path);
    if (it == values->end()) {
        return false;
    }
    if (value) {
        *value = it->second;
    }

    return true;
}

std::vector<TfToken>
GeoUsdConvert::fieldNames(const SdfPath& path) const
{
    std::vector<TfToken> names;
    const SpecEntry* e = findEntry(path);
    if (!e) {
        return names;
    }
    if (e->prototype >= 0) {
        return delegateFor(*e)->fieldNames(path);
    }
    names.reserve(e->fields.size() + 1);
    for (const auto& f : e->fields) {
        names.push_back(f.first);
    }
    if (e->lazyDefault) {
        names.push_back(SdfFieldKeys->Default);
    }

    return names;
}

void
GeoUsdConvert::visitPrim(const SdfPath& path,
                         const std::function<bool(const SdfPath&)>& visitor,
                         bool* stop) const
{
    const SpecEntry* e = findEntry(path);
    if (!e || *stop) {
        return;
    }
    if (e->prototype >= 0) {
        delegateFor(*e)->visitPrim(path, visitor, stop);

        return;
    }
    if (!visitor(path)) {
        *stop = true;

        return;
    }
    for (const TfToken& prop : e->properties) {
        if (!visitor(path.AppendProperty(prop))) {
            *stop = true;

            return;
        }
    }
    for (const TfToken& child : e->primChildren) {
        visitPrim(path.AppendChild(child), visitor, stop);
        if (*stop) {
            return;
        }
    }
}

void
GeoUsdConvert::visitSpecs(const std::function<bool(const SdfPath&)>& visitor) const
{
    bool stop = false;
    const SpecEntry* top = findEntry(_topPath);
    if (!top) {
        return;
    }
    if (top->type != SdfSpecTypePseudoRoot) {
        visitPrim(_topPath, visitor, &stop);

        return;
    }
    if (!visitor(_topPath)) {
        return;
    }
    for (const TfToken& child : top->primChildren) {
        visitPrim(_topPath.AppendChild(child), visitor, &stop);
        if (stop) {
            return;
        }
    }
}

bool
GeoUsdConvert::author(const SdfLayerHandle& layer,
                      UsdTimeCode time,
                      std::string* errorMessage) const
{
    if (!layer) {
        if (errorMessage) {
            *errorMessage = "No layer to author geometry into";
        }

        return false;
    }
    bool ok = true;
    SdfChangeBlock block;
    visitSpecs([&](const SdfPath& path) {
        ok = authorSpec(layer, path, time, errorMessage);

        return ok;
    });

    return ok;
}

bool
GeoUsdConvert::authorSpec(const SdfLayerHandle& layer,
                          const SdfPath& path,
                          UsdTimeCode time,
                          std::string* errorMessage) const
{
    const SdfSpecType type = specType(path);
    if (type == SdfSpecTypePseudoRoot) {
        VtValue defaultPrim;
        if (field(path, SdfFieldKeys->DefaultPrim, &defaultPrim) && defaultPrim.IsHolding<TfToken>()) {
            layer->SetDefaultPrim(defaultPrim.UncheckedGet<TfToken>());
        }

        return true;
    }
    const SpecEntry* entry = findEntry(path);
    if (entry && entry->prototype >= 0) {
        entry = delegateFor(*entry)->findEntry(path);
    }
    const bool staticTopology = ((_options.topology == eGeoUsdTopologyStatic) && (type == SdfSpecTypeAttribute) && isTopologyProperty(path.GetNameToken())) || (entry && entry->defaultOnly);
    SdfVariability variability = SdfVariabilityVarying;
    VtValue v;
    if (field(path, SdfFieldKeys->Variability, &v) && v.IsHolding<SdfVariability>()) {
        variability = v.UncheckedGet<SdfVariability>();
    }
    // A time-sampled copy authors every frame into one layer, so each frame after the first
    // finds the property specs already there. Sdf refuses to create a property spec twice.
    bool created = false;
    if (type == SdfSpecTypePrim) {
        created = SdfJustCreatePrimInLayer(layer, path);
    } else if (layer->GetSpecType(path) == type) {
        created = true;
    } else if (type == SdfSpecTypeAttribute) {
        VtValue typeName;
        field(path, SdfFieldKeys->TypeName, &typeName);
        const SdfValueTypeName valueType = SdfSchema::GetInstance().FindType(typeName.GetWithDefault<TfToken>());
        created = valueType && SdfJustCreatePrimAttributeInLayer(layer, path, valueType, variability, false);
    } else if (type == SdfSpecTypeRelationship) {
        created = SdfJustCreateRelationshipInLayer(layer, path, variability, false);
    }
    if (!created) {
        if (errorMessage) {
            *errorMessage = "Could not author " + path.GetString();
        }

        return false;
    }
    for (const TfToken& name : fieldNames(path)) {
        if (name == SdfChildrenKeys->PrimChildren || name == SdfChildrenKeys->PropertyChildren) {
            continue;
        }
        VtValue value;
        if (!field(path, name, &value)) {
            continue;
        }
        if (name == SdfFieldKeys->Default && !time.IsDefault() && variability == SdfVariabilityVarying) {
            if (staticTopology) {
                // Every frame finds the first one's default there already.
                if (!layer->HasField(path, SdfFieldKeys->Default)) {
                    layer->SetField(path, name, value);
                }
            } else {
                layer->SetTimeSample(path, time.GetValue(), value);
            }
        } else {
            layer->SetField(path, name, value);
        }
    }

    return true;
}

// ---------------------------------------------------------------------------------------------
// Unpacking

namespace {

void
copyAcross(const GeoAttribute& src,
           std::size_t srcOffset,
           GeoAttribute& dst,
           std::size_t dstOffset)
{
    const int tuple = src.tupleSize();
    if (src.isArray()) {
        switch (src.storage()) {
        case eGeoStorageInt32: {
            std::vector<std::int32_t> v;
            src.getArray<std::int32_t>(srcOffset, v);
            dst.setArray<std::int32_t>(dstOffset, v);
            break;
        }
        case eGeoStorageInt64: {
            std::vector<std::int64_t> v;
            src.getArray<std::int64_t>(srcOffset, v);
            dst.setArray<std::int64_t>(dstOffset, v);
            break;
        }
        case eGeoStorageFloat32: {
            std::vector<float> v;
            src.getArray<float>(srcOffset, v);
            dst.setArray<float>(dstOffset, v);
            break;
        }
        case eGeoStorageFloat64: {
            std::vector<double> v;
            src.getArray<double>(srcOffset, v);
            dst.setArray<double>(dstOffset, v);
            break;
        }
        case eGeoStorageString: {
            std::vector<std::string> v;
            src.getStringArray(srcOffset, v);
            dst.setStringArray(dstOffset, v);
            break;
        }
        case eGeoStorageDict:
            break;
        }

        return;
    }
    switch (src.storage()) {
    case eGeoStorageInt32: {
        std::int32_t buf[GeoAttribute::kMaxTupleSize];
        src.getTuple<std::int32_t>(srcOffset, std::span<std::int32_t>(buf, std::size_t(tuple)));
        dst.setTuple<std::int32_t>(dstOffset, std::span<const std::int32_t>(buf, std::size_t(tuple)));
        break;
    }
    case eGeoStorageInt64: {
        std::int64_t buf[GeoAttribute::kMaxTupleSize];
        src.getTuple<std::int64_t>(srcOffset, std::span<std::int64_t>(buf, std::size_t(tuple)));
        dst.setTuple<std::int64_t>(dstOffset, std::span<const std::int64_t>(buf, std::size_t(tuple)));
        break;
    }
    case eGeoStorageFloat32: {
        float buf[GeoAttribute::kMaxTupleSize];
        src.getTuple<float>(srcOffset, std::span<float>(buf, std::size_t(tuple)));
        dst.setTuple<float>(dstOffset, std::span<const float>(buf, std::size_t(tuple)));
        break;
    }
    case eGeoStorageFloat64: {
        double buf[GeoAttribute::kMaxTupleSize];
        src.getTuple<double>(srcOffset, std::span<double>(buf, std::size_t(tuple)));
        dst.setTuple<double>(dstOffset, std::span<const double>(buf, std::size_t(tuple)));
        break;
    }
    case eGeoStorageString:
        for (int c = 0; c < tuple; ++c) {
            dst.setString(dstOffset, src.getString(srcOffset, c), c);
        }
        break;
    case eGeoStorageDict:
        break;
    }
}

// Normals take the inverse transpose of the linear part, vectors the linear part itself.
void
transformDirections(GeoAttribute& a,
                    const std::vector<std::size_t>& offsets,
                    const GeoMatrix4& m)
{
    if (a.tupleSize() != 3 || a.isArray() || (a.typeInfo() != eGeoTypeInfoNormal && a.typeInfo() != eGeoTypeInfoVector)) {
        return;
    }
    GeoMatrix4 linear = m;
    linear[3] = linear[7] = linear[11] = 0.;
    if (a.typeInfo() == eGeoTypeInfoNormal) {
        const std::optional<GeoMatrix4> inv = geoMatrixInverse(linear);
        if (!inv) {
            return;
        }
        GeoMatrix4 t = *inv;
        transpose16(t.data());
        linear = t;
    }
    for (std::size_t off : offsets) {
        double v[3];
        if (a.storage() == eGeoStorageFloat32) {
            float f[3];
            a.getTuple<float>(off, std::span<float>(f, 3));
            v[0] = f[0];
            v[1] = f[1];
            v[2] = f[2];
        } else if (a.storage() == eGeoStorageFloat64) {
            a.getTuple<double>(off, std::span<double>(v, 3));
        } else {
            return;
        }
        double r[3];
        for (int i = 0; i < 3; ++i) {
            r[i] = linear[std::size_t(i * 4)] * v[0] + linear[std::size_t(i * 4 + 1)] * v[1] + linear[std::size_t(i * 4 + 2)] * v[2];
        }
        if (a.storage() == eGeoStorageFloat32) {
            const float f[3] = { float(r[0]), float(r[1]), float(r[2]) };
            a.setTuple<float>(off, std::span<const float>(f, 3));
        } else {
            a.setTuple<double>(off, std::span<const double>(r, 3));
        }
    }
}

} // namespace

GeoDetail
geoUnpackPackedGeometry(const GeoDetail& source,
                        std::vector<std::string>* warnings)
{
    std::vector<GeoOffset> packed;
    forEachLive(source.primitiveMap(), [&](GeoOffset off) {
        if (source.primitiveType(off) == eGeoPrimitivePackedGeometry) {
            packed.push_back(off);
        }
    });
    if (packed.empty()) {
        return source;
    }
    bool warnedUSD = false;
    GeoDetailBuilder b(source);
    const std::vector<std::string> outerGroups = source.groupNames(eGeoAttribClassPrimitive);
    for (GeoOffset outer : packed) {
        const GeoDetailConstPtr contained = geoPackedDetail(source, outer);
        if (!contained) {
            continue;
        }
        const GeoDetail flat = geoUnpackPackedGeometry(*contained, warnings);
        const GeoMatrix4 xform = geoPackedTransform(source, outer);

        std::vector<GeoOffset> pointMap(flat.elementOffsetSize(eGeoAttribClassPoint), GeoIndexMap::kInvalidOffset);
        std::vector<std::size_t> srcPoints;
        std::vector<std::size_t> dstPoints;
        const GeoOffset firstPoint = b.appendPoints(flat.pointCount());
        GeoOffset next = firstPoint;
        forEachLive(flat.pointMap(), [&](GeoOffset p) {
            pointMap[std::size_t(p)] = next;
            srcPoints.push_back(std::size_t(p));
            dstPoints.push_back(std::size_t(next));
            const std::array<double, 3> pos = geoTransformPoint(xform, flat.pointPosition(p));
            b.setPointPosition(next, pos[0], pos[1], pos[2]);
            ++next;
        });

        std::vector<std::size_t> srcPrims;
        std::vector<std::size_t> dstPrims;
        std::vector<std::size_t> srcVertices;
        std::vector<std::size_t> dstVertices;
        forEachLive(flat.primitiveMap(), [&](GeoOffset prim) {
            const GeoPrimitiveTypeEnum type = flat.primitiveType(prim);
            const GeoVertexRange r = flat.primitiveVertices(prim);
            if (type == eGeoPrimitiveVDB) {
                // The packed transform goes onto the grid's own transform, so the volume lands where
                // its copy was drawn; the tree is shared, not copied.
                const GeoOffset created = geoAppendVDB(b, pointMap[std::size_t(flat.vertexPoint(r.start))], geoVDB(flat, prim), geoVDBName(flat, prim));
                geoTransformVDB(b, created, xform);
                srcPrims.push_back(std::size_t(prim));
                dstPrims.push_back(std::size_t(created));
                srcVertices.push_back(std::size_t(r.start));
                dstVertices.push_back(std::size_t(b.detail().primitiveVertices(created).start));

                return;
            }
            if (type != eGeoPrimitivePolygon && type != eGeoPrimitivePolyline && type != eGeoPrimitiveBezierCurve) {
                // flat is already unpacked, so only packed USD references are left here: they name a
                // stage prim, not geometry this detail holds.
                if (!warnedUSD && warnings) {
                    warnings->push_back("Packed USD references inside packed geometry are dropped when unpacking: their geometry lives on a stage, not in the packed contents");
                    warnedUSD = true;
                }

                return;
            }
            std::vector<GeoOffset> corners;
            corners.reserve(std::size_t(r.count));
            for (GeoOffset v = r.start; v < r.start + r.count; ++v) {
                corners.push_back(pointMap[std::size_t(flat.vertexPoint(v))]);
            }
            GeoOffset created = 0;
            if (type == eGeoPrimitiveBezierCurve) {
                const GeoBezierCurve curve(flat, prim);
                const std::int32_t vertexCount = std::int32_t(r.count);
                created = b.appendBezierCurves(curve.order(), curve.closed(), std::span<const std::int32_t>(&vertexCount, 1), corners);
            } else {
                created = b.appendPrimitive(type, corners);
            }
            srcPrims.push_back(std::size_t(prim));
            dstPrims.push_back(std::size_t(created));
            const GeoVertexRange nr = b.detail().primitiveVertices(created);
            for (GeoOffset k = 0; k < r.count; ++k) {
                srcVertices.push_back(std::size_t(r.start + k));
                dstVertices.push_back(std::size_t(nr.start + k));
            }
        });

        const std::pair<GeoAttribClassEnum, std::pair<const std::vector<std::size_t>*, const std::vector<std::size_t>*>> classes[] = {
            { eGeoAttribClassPoint, { &srcPoints, &dstPoints } },
            { eGeoAttribClassVertex, { &srcVertices, &dstVertices } },
            { eGeoAttribClassPrimitive, { &srcPrims, &dstPrims } },
        };
        for (const auto& [cls, maps] : classes) {
            for (std::size_t i = 0; i < flat.attributeCount(cls); ++i) {
                const GeoAttribute& src = flat.attribute(cls, i);
                if ((cls == eGeoAttribClassPoint && src.name() == GeoDetail::kPositionName) || (cls == eGeoAttribClassPrimitive && isPackedIntrinsic(src.name()))) {
                    continue;
                }
                GeoAttribute* dst = b.attributeForWriting(cls, src.name());
                if (dst && !(dst->desc() == src.desc())) {
                    if (warnings) {
                        warnings->push_back("The attribute " + src.name() + " differs in type between packed contents and their container; it is not unpacked");
                    }
                    continue;
                }
                if (!dst) {
                    dst = &b.addAttribute(cls, src.desc());
                }
                for (std::size_t k = 0; k < maps.first->size(); ++k) {
                    copyAcross(src, (*maps.first)[k], *dst, (*maps.second)[k]);
                }
                transformDirections(*dst, *maps.second, xform);
            }
        }

        for (std::size_t i = 0; i < source.attributeCount(eGeoAttribClassPrimitive); ++i) {
            const std::string& name = source.attribute(eGeoAttribClassPrimitive, i).name();
            if (isPackedIntrinsic(name)) {
                continue;
            }
            GeoAttribute* a = b.attributeForWriting(eGeoAttribClassPrimitive, name);
            if (!a) {
                continue;
            }
            for (std::size_t prim : dstPrims) {
                // A volume's name is its field's name, which the container's name must not replace.
                if (name == kGeoNameAttr && b.detail().primitiveType(GeoOffset(prim)) == eGeoPrimitiveVDB) {
                    continue;
                }
                // The container has no curve order of its own to overwrite the contained curve's.
                if ((name == kGeoBezierOrderAttr || name == kGeoBezierClosedAttr) && b.detail().primitiveType(GeoOffset(prim)) == eGeoPrimitiveBezierCurve) {
                    continue;
                }
                a->copyElement(prim, std::size_t(outer));
            }
        }
        for (const std::string& g : outerGroups) {
            const GeoElementGroup* group = source.findGroup(eGeoAttribClassPrimitive, g);
            if (!group || !group->contains(outer)) {
                continue;
            }
            GeoElementGroup* writable = b.groupForWriting(eGeoAttribClassPrimitive, g);
            for (std::size_t prim : dstPrims) {
                writable->add(GeoOffset(prim));
            }
        }
    }
    b.deletePrimitives(packed, true);

    return b.finish();
}

// ---------------------------------------------------------------------------------------------
// Reading USD back

namespace {

struct ReadTarget {
    GeoDetailBuilder& builder;
    std::vector<std::string>* warnings;
    std::string primPath;

    void warn(const std::string& message) const
    {
        if (warnings) {
            warnings->push_back(primPath + ": " + message);
        }
    }
};

GeoAttribute*
writableAttribute(ReadTarget& t,
                  GeoAttribClassEnum cls,
                  const GeoAttributeDesc& desc)
{
    GeoAttribute* a = t.builder.attributeForWriting(cls, desc.name);
    if (a && !(a->desc() == desc)) {
        t.warn("the attribute " + desc.name + " already exists with another type; its values are skipped");

        return nullptr;
    }

    return a ? a : &t.builder.addAttribute(cls, desc);
}

void
scatterComponents(GeoAttribute& a,
                  const std::vector<std::size_t>& offsets,
                  const std::vector<std::uint64_t>& flat)
{
    const std::span<const std::size_t> at(offsets.data(), offsets.size());
    const std::size_t scalars = offsets.size() * std::size_t(a.tupleSize());
    switch (a.storage()) {
    case eGeoStorageInt32:
        a.scatterDense<std::int32_t>(at, std::span<const std::int32_t>(reinterpret_cast<const std::int32_t*>(flat.data()), scalars));
        break;
    case eGeoStorageInt64:
        a.scatterDense<std::int64_t>(at, std::span<const std::int64_t>(reinterpret_cast<const std::int64_t*>(flat.data()), scalars));
        break;
    case eGeoStorageFloat32:
        a.scatterDense<float>(at, std::span<const float>(reinterpret_cast<const float*>(flat.data()), scalars));
        break;
    case eGeoStorageFloat64:
        a.scatterDense<double>(at, std::span<const double>(reinterpret_cast<const double*>(flat.data()), scalars));
        break;
    case eGeoStorageDict:
    case eGeoStorageString:
        break;
    }
}

// Writes @p value, one element per offset (only the first for the detail class, and with
// @p broadcast, the first for every offset), into the attribute @p name. uv widens texture
// coordinates to three components. A non-transforming attribute drops its type info, which is
// what geometry transforms go by. False when the value is skipped.
bool
readValue(ReadTarget& t,
          GeoAttribClassEnum cls,
          const std::string& name,
          const SdfValueTypeName& typeName,
          int elementSize,
          const VtValue& value,
          const std::vector<std::size_t>& offsets,
          bool nonTransforming = false,
          bool broadcast = false)
{
    const SdfValueTypeName scalar = typeName.GetScalarType();
    const std::size_t expected = offsets.size();
    const bool oneValue = broadcast || cls == eGeoAttribClassDetail;

    if (scalar == SdfValueTypeNames->Bool) {
        VtBoolArray flags;
        if (value.IsHolding<VtBoolArray>()) {
            flags = value.UncheckedGet<VtBoolArray>();
        } else if (value.IsHolding<bool>()) {
            flags = VtBoolArray(1, value.UncheckedGet<bool>());
        }
        if (cls == eGeoAttribClassDetail || (broadcast ? flags.empty() : flags.size() != expected)) {
            t.warn("the bool primvar " + name + " does not match its interpolation and is skipped");

            return false;
        }
        GeoElementGroup& group = t.builder.addGroup(cls, name);
        for (std::size_t i = 0; i < expected; ++i) {
            if (flags[broadcast ? 0 : i]) {
                group.add(GeoOffset(offsets[i]));
            }
        }

        return true;
    }

    if (scalar == SdfValueTypeNames->String || scalar == SdfValueTypeNames->Token) {
        std::vector<std::string> strings;
        if (value.IsHolding<VtStringArray>()) {
            const VtStringArray& a = value.UncheckedGet<VtStringArray>();
            strings.assign(a.begin(), a.end());
        } else if (value.IsHolding<VtTokenArray>()) {
            for (const TfToken& tok : value.UncheckedGet<VtTokenArray>()) {
                strings.push_back(tok.GetString());
            }
        } else if (value.IsHolding<std::string>()) {
            strings.push_back(value.UncheckedGet<std::string>());
        } else if (value.IsHolding<TfToken>()) {
            strings.push_back(value.UncheckedGet<TfToken>().GetString());
        }
        if (oneValue ? strings.empty() : strings.size() != expected) {
            t.warn("the primvar " + name + " does not match its interpolation and is skipped");

            return false;
        }
        GeoAttributeDesc desc;
        desc.name = name;
        desc.storage = eGeoStorageString;
        GeoAttribute* a = writableAttribute(t, cls, desc);
        if (!a) {
            return false;
        }
        for (std::size_t i = 0; i < expected; ++i) {
            a->setString(offsets[i], strings[oneValue ? 0 : i]);
        }

        return true;
    }

    const GeoUsdType* type = findReadType(scalar);
    if (!type) {
        t.warn("the primvar " + name + " has the unsupported type " + scalar.GetAsToken().GetString() + " and is skipped");

        return false;
    }
    std::vector<std::uint64_t> flat;
    std::size_t count = 0;
    if (!type->unpack(value, &flat, &count)) {
        t.warn("the primvar " + name + " holds an unexpected value and is skipped");

        return false;
    }
    const bool texCoord = name == "uv" && type->storage == eGeoStorageFloat32 && type->tupleSize == 2 && elementSize <= 1;
    int tuple = type->tupleSize * std::max(1, elementSize);
    if (tuple > GeoAttribute::kMaxTupleSize || (elementSize > 1 && type->tupleSize == 16)) {
        t.warn("the primvar " + name + " has too many components and is skipped");

        return false;
    }
    const std::size_t elements = count / std::size_t(std::max(1, elementSize));
    if (oneValue ? elements == 0 : elements != expected) {
        t.warn("the primvar " + name + " does not match its interpolation and is skipped");

        return false;
    }
    if (type->typeInfo == eGeoTypeInfoMatrix) {
        double* m = reinterpret_cast<double*>(flat.data());
        for (std::size_t i = 0; i < count; ++i) {
            transpose16(m + i * 16);
        }
    }
    if (broadcast && expected > 1) {
        const bool wide = type->storage == eGeoStorageInt64 || type->storage == eGeoStorageFloat64;
        const std::size_t elementBytes = std::size_t(tuple) * (wide ? 8 : 4);
        std::vector<std::uint64_t> repeated((expected * elementBytes + 7) / 8, 0);
        unsigned char* out = reinterpret_cast<unsigned char*>(repeated.data());
        for (std::size_t i = 0; i < expected; ++i) {
            std::memcpy(out + i * elementBytes, flat.data(), elementBytes);
        }
        flat.swap(repeated);
    }
    if (texCoord) {
        std::vector<std::uint64_t> widened((expected * 3 * 4 + 7) / 8, 0);
        const float* in = reinterpret_cast<const float*>(flat.data());
        float* out = reinterpret_cast<float*>(widened.data());
        for (std::size_t i = 0; i < expected; ++i) {
            out[i * 3] = in[i * 2];
            out[i * 3 + 1] = in[i * 2 + 1];
            out[i * 3 + 2] = 0.f;
        }
        flat.swap(widened);
        tuple = 3;
    }
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = type->storage;
    desc.tupleSize = tuple;
    desc.typeInfo = (elementSize > 1 || nonTransforming) ? eGeoTypeInfoNone : (texCoord ? eGeoTypeInfoTextureCoord : type->typeInfo);
    GeoAttribute* a = writableAttribute(t, cls, desc);
    if (!a) {
        return false;
    }
    scatterComponents(*a, offsets, flat);

    return true;
}

void
writeString(ReadTarget& t,
            GeoAttribClassEnum cls,
            const std::string& name,
            const std::vector<std::size_t>& offsets,
            const std::string& value)
{
    if (name.empty() || offsets.empty()) {
        return;
    }
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageString;
    if (GeoAttribute* a = writableAttribute(t, cls, desc)) {
        for (std::size_t off : offsets) {
            a->setString(off, value);
        }
    }
}

void
fillString(ReadTarget& t,
           GeoAttribClassEnum cls,
           const char* name,
           std::size_t begin,
           std::size_t end,
           const std::string& value)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageString;
    if (GeoAttribute* a = writableAttribute(t, cls, desc)) {
        const std::int32_t index = a->internString(value);
        a->fill<std::int32_t>(begin, end, std::span<const std::int32_t>(&index, 1));
    }
}

void
fillMatrix(ReadTarget& t,
           GeoAttribClassEnum cls,
           const char* name,
           std::size_t begin,
           std::size_t end,
           const GfMatrix4d& value)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageFloat64;
    desc.tupleSize = 16;
    if (GeoAttribute* a = writableAttribute(t, cls, desc)) {
        const GeoMatrix4 m = geoMatrixFromUsd(value);
        a->fill<double>(begin, end, std::span<const double>(m.data(), m.size()));
    }
}

// usdactive only exists once an inactive prim is read, so the geometry read before then is
// marked active when it is created, and every prim read after writes its own state.
void
writeActive(ReadTarget& t,
            GeoAttribClassEnum cls,
            const std::vector<std::size_t>& offsets,
            bool active)
{
    if (offsets.empty() || (active && !t.builder.detail().findAttribute(cls, kGeoUsdActiveAttr))) {
        return;
    }
    GeoAttributeDesc desc;
    desc.name = kGeoUsdActiveAttr;
    desc.storage = eGeoStorageInt32;
    const bool created = !t.builder.detail().findAttribute(cls, kGeoUsdActiveAttr);
    GeoAttribute* a = writableAttribute(t, cls, desc);
    if (!a) {
        return;
    }
    if (created) {
        const std::size_t first = *std::min_element(offsets.begin(), offsets.end());
        for (std::size_t off = 0; off < first; ++off) {
            a->set<std::int32_t>(off, 1);
        }
    }
    for (std::size_t off : offsets) {
        a->set<std::int32_t>(off, active ? 1 : 0);
    }
}

// Names the prim on the elements it became and records where they were read from.
void
writeOwnerRecords(ReadTarget& target,
                  GeoAttribClassEnum ownerClass,
                  const std::vector<std::size_t>& ownerOffsets,
                  const UsdPrim& prim,
                  UsdTimeCode time,
                  const GfMatrix4d* worldTransform,
                  const GeoUsdReadOptions& options)
{
    writeString(target, ownerClass, options.pathAttribute, ownerOffsets, prim.GetPath().GetString());
    writeString(target, ownerClass, options.nameAttribute, ownerOffsets, prim.GetName().GetString());
    writeActive(target, ownerClass, ownerOffsets, prim.IsActive());
    if (!ownerOffsets.empty()) {
        const GfMatrix4d usdXform = worldTransform ? *worldTransform : GfMatrix4d(1.);
        GfMatrix4d rootXform(1.);
        if (options.rootXform) {
            rootXform = *options.rootXform;
        } else {
            double det = 0.;
            const GfMatrix4d inverse = usdXform.GetInverse(&det);
            const GfMatrix4d world = UsdGeomImageable(prim).ComputeLocalToWorldTransform(time);
            rootXform = (std::abs(det) < 1e-12) ? world : inverse * world;
        }
        // The owners of one prim are appended together, so they are one run of offsets.
        const std::size_t begin = ownerOffsets.front();
        const std::size_t end = ownerOffsets.back() + 1;
        fillString(target, ownerClass, kGeoUsdSourcePathAttr, begin, end, prim.GetPath().GetString());
        fillString(target, ownerClass, kGeoUsdRootPathAttr, begin, end, options.rootPath.empty() ? prim.GetPath().GetString() : options.rootPath);
        fillMatrix(target, ownerClass, kGeoUsdXformAttr, begin, end, usdXform);
        fillMatrix(target, ownerClass, kGeoUsdRootXformAttr, begin, end, rootXform);
    }
}

std::string
boundMaterialPath(const UsdPrim& prim)
{
    const UsdShadeMaterial material = UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial();

    return material ? material.GetPath().GetString() : std::string();
}

// Import Attributes covers the attributes no schema reads: primvars have their own filter and
// transforms are read as the prim's.
bool
isCustomReadable(const UsdAttribute& attribute)
{
    return attribute.IsCustom() && !UsdGeomPrimvar::IsPrimvar(attribute) && !UsdGeomXformOp::IsXformOp(attribute);
}

struct ReadElementCounts {
    std::size_t points = 0;
    std::size_t vertices = 0;
    std::size_t primitives = 0;
};

struct PrimTopology {
    VtVec3fArray points;
    VtIntArray counts;
    VtIntArray indices;
    // Cubic curves other than Bezier ones are read as polylines through their control points.
    bool cubic = false;
    bool asBezier = false;
    bool bezierClosed = false;
};

// geoUsdReadConstants() goes by the same checks as geoUsdReadPrim(), so a prim the read skips
// holds no value in the Primitive If Different decision.
bool
readTopology(const UsdPrim& prim,
             UsdTimeCode time,
             PrimTopology* topology,
             std::string* error)
{
    const bool isMesh = prim.IsA<UsdGeomMesh>();
    const bool isCurves = prim.IsA<UsdGeomBasisCurves>();
    if (!isMesh && !isCurves && !prim.IsA<UsdGeomPoints>()) {
        *error = "only meshes, basis curves, points and volumes can be unpacked, not " + prim.GetTypeName().GetString();

        return false;
    }
    VtVec3fArray& points = topology->points;
    VtIntArray& counts = topology->counts;
    VtIntArray& indices = topology->indices;
    UsdGeomPointBased(prim).GetPointsAttr().Get(&points, time);
    if (isMesh) {
        const UsdGeomMesh mesh(prim);
        mesh.GetFaceVertexCountsAttr().Get(&counts, time);
        mesh.GetFaceVertexIndicesAttr().Get(&indices, time);
        std::size_t total = 0;
        for (int c : counts) {
            if (c < 3) {
                *error = "a face has fewer than three vertices";

                return false;
            }
            total += std::size_t(c);
        }
        if (total != indices.size()) {
            *error = "faceVertexCounts and faceVertexIndices disagree";

            return false;
        }
        for (int i : indices) {
            if (i < 0 || std::size_t(i) >= points.size()) {
                *error = "a face vertex index is out of range";

                return false;
            }
        }
    } else if (isCurves) {
        const UsdGeomBasisCurves curves(prim);
        curves.GetCurveVertexCountsAttr().Get(&counts, time);
        std::size_t total = 0;
        for (int c : counts) {
            if (c < 2) {
                *error = "a curve has fewer than two vertices";

                return false;
            }
            total += std::size_t(c);
        }
        if (total != points.size()) {
            *error = "curveVertexCounts does not match the point count";

            return false;
        }
        TfToken curveType;
        curves.GetTypeAttr().Get(&curveType, time);
        TfToken basis(UsdGeomTokens->bezier);
        curves.GetBasisAttr().Get(&basis, time);
        TfToken wrap(UsdGeomTokens->nonperiodic);
        curves.GetWrapAttr().Get(&wrap, time);
        if (curveType == UsdGeomTokens->cubic && basis == UsdGeomTokens->bezier) {
            topology->bezierClosed = wrap == UsdGeomTokens->periodic;
            topology->asBezier = true;
            for (int c : counts) {
                topology->asBezier = topology->asBezier && geoBezierVertexCountValid(kGeoBezierDefaultOrder, topology->bezierClosed, c);
            }
        }
        topology->cubic = curveType != UsdGeomTokens->linear && !topology->asBezier;
        indices.resize(points.size());
        for (std::size_t i = 0; i < points.size(); ++i) {
            indices[i] = int(i);
        }
    }

    return true;
}

bool
isDictPrimvar(const UsdGeomPrimvar& pv)
{
    const VtValue tag = pv.GetAttr().GetCustomDataByKey(TfToken(kDictPrimvarTag));

    return tag.IsHolding<bool>() && tag.UncheckedGet<bool>();
}

bool
writeDict(ReadTarget& t,
          GeoAttribClassEnum cls,
          const std::string& name,
          const std::vector<GeoDictConstPtr>& dicts,
          const std::vector<std::size_t>& offsets)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageDict;
    GeoAttribute* a = writableAttribute(t, cls, desc);
    if (!a) {
        return false;
    }
    for (std::size_t i = 0; i < offsets.size(); ++i) {
        a->setDict(offsets[i], dicts[i]);
    }

    return true;
}

bool
readDictPrimvar(ReadTarget& t,
                GeoAttribClassEnum cls,
                const std::string& name,
                const VtValue& value,
                const std::vector<std::size_t>& offsets)
{
    const std::size_t expected = offsets.size();
    if (!value.IsHolding<VtStringArray>()) {
        t.warn("the dict primvar " + name + " holds an unexpected value and is skipped");

        return false;
    }
    const VtStringArray& strings = value.UncheckedGet<VtStringArray>();
    if (strings.size() < expected || (cls != eGeoAttribClassDetail && strings.size() != expected)) {
        t.warn("the dict primvar " + name + " does not match its interpolation and is skipped");

        return false;
    }
    std::unordered_map<std::string, GeoDictConstPtr> cache;
    std::vector<GeoDictConstPtr> dicts;
    dicts.reserve(expected);
    for (std::size_t i = 0; i < expected; ++i) {
        auto it = cache.find(strings[i]);
        if (it == cache.end()) {
            try {
                it = cache.emplace(strings[i], geoDictFromJson(strings[i])).first;
            } catch (const GeoDictJsonError& e) {
                t.warn("the dict primvar " + name + " is not valid JSON (" + e.what() + ") and is skipped");

                return false;
            }
        }
        dicts.push_back(it->second);
    }
    return writeDict(t, cls, name, dicts, offsets);
}

// Takes back the dicts the bridge wrote as customData; only the names it recorded are read, so
// other customData stays where it is.
void
readDictCustomData(ReadTarget& t,
                   const UsdPrim& prim,
                   const std::vector<std::size_t>& primOffsets)
{
    const VtDictionary data = prim.GetCustomData();
    const std::vector<std::size_t> detailOffsets { 0 };
    const std::pair<const char*, GeoAttribClassEnum> classes[] = {
        { "detail", eGeoAttribClassDetail },
        { "primitive", eGeoAttribClassPrimitive },
    };
    for (const auto& [label, cls] : classes) {
        const VtValue names = prim.GetCustomDataByKey(TfToken(std::string("natron:dictKeys:") + label));
        if (!names.IsHolding<VtStringArray>()) {
            continue;
        }
        const std::vector<std::size_t>& offsets = cls == eGeoAttribClassDetail ? detailOffsets : primOffsets;
        for (const std::string& name : names.UncheckedGet<VtStringArray>()) {
            const auto it = data.find(name);
            GeoDictConstPtr dict;
            if (it == data.end() || !it->second.IsHolding<VtDictionary>() || !geoDictFromVt(it->second.UncheckedGet<VtDictionary>(), &dict)) {
                t.warn("the customData dict " + name + " is missing or holds a value a dict cannot and is skipped");
                continue;
            }
            if (offsets.empty()) {
                continue;
            }
            writeDict(t, cls, name, std::vector<GeoDictConstPtr>(offsets.size(), dict), offsets);
        }
    }
}

// The volume's file-backed OpenVDB fields as VDB primitives; every grid is read before the first is
// appended, so an aborted read, which returns false, leaves the builder as it was.
bool
readVolume(const UsdPrim& prim,
           UsdTimeCode time,
           const GfMatrix4d* worldTransform,
           GeoDetailBuilder& builder,
           std::vector<std::string>* warnings,
           const GeoVDBAbortFunc& aborted,
           std::vector<std::size_t>* primOffsets)
{
    ReadTarget target { builder, warnings, prim.GetPath().GetString() };
    struct ReadGrid {
        GeoVDBGridBaseConstPtr grid;
        std::string name;
        std::string field;
    };
    std::vector<ReadGrid> grids;
    for (const auto& [name, fieldPath] : UsdVolVolume(prim).GetFieldPaths()) {
        if (aborted && aborted()) {
            return false;
        }
        const UsdPrim fieldPrim = prim.GetStage()->GetPrimAtPath(fieldPath);
        if (!fieldPrim || !fieldPrim.IsA<UsdVolOpenVDBAsset>()) {
            target.warn("the field " + name.GetString() + " is not an OpenVDB asset and is skipped");
            continue;
        }
        const UsdVolOpenVDBAsset asset(fieldPrim);
        SdfAssetPath file;
        asset.GetFilePathAttr().Get(&file, time);
        const std::string resolved = file.GetResolvedPath().empty() ? file.GetAssetPath() : file.GetResolvedPath();
        if (resolved.empty()) {
            target.warn("the field " + name.GetString() + " has no file and is skipped");
            continue;
        }
        TfToken gridName;
        asset.GetFieldNameAttr().Get(&gridName, time);
        std::string error;
        GeoVDBGridBaseConstPtr grid;
        bool read = false;
        if (gridName.IsEmpty()) {
            // A field with no name takes the file's first grid, never the helper grid; only that
            // one is read, not the whole file.
            std::vector<std::string> names;
            read = geoVDBFileGridNames(resolved, &names, &error);
            names.erase(std::remove(names.begin(), names.end(), std::string(kGeoVDBOnesGridName)), names.end());
            read = read && !names.empty();
            if (read) {
                read = geoReadVDBGrid(resolved, names.front(), &grid, &error, 0, aborted);
            } else if (error.empty()) {
                error = resolved + " holds no grid";
            }
        } else {
            int index = 0;
            asset.GetFieldIndexAttr().Get(&index, time);
            read = geoReadVDBGrid(resolved, gridName.GetString(), &grid, &error, index, aborted);
        }
        if (aborted && aborted()) {
            return false;
        }
        if (!read) {
            target.warn("the field " + name.GetString() + " is skipped: " + error);
            continue;
        }
        std::string gridLabel = gridName.GetString();
        if (gridLabel.empty()) {
            gridLabel = geoVDBGridName(*grid);
            if (gridLabel.empty()) {
                gridLabel = name.GetString();
            }
        }
        grids.push_back({ grid, std::move(gridLabel), name.GetString() });
    }
    if (grids.empty()) {
        return true;
    }

    for (const ReadGrid& read : grids) {
        const GeoOffset off = geoAppendVDB(builder, read.grid, read.name);
        if (worldTransform) {
            const GeoMatrix4 world = geoMatrixFromUsd(*worldTransform);
            geoTransformVDB(builder, off, world);
            const GeoOffset point = builder.detail().vertexPoint(builder.detail().primitiveVertices(off).start);
            const std::array<double, 3> origin = geoTransformPoint(world, builder.detail().pointPosition(point));
            builder.setPointPosition(point, origin[0], origin[1], origin[2]);
        }
        primOffsets->push_back(std::size_t(off));
    }
    GeoAttributeDesc fieldDesc;
    fieldDesc.name = kGeoUsdFieldAttr;
    fieldDesc.storage = eGeoStorageString;
    if (GeoAttribute* field = writableAttribute(target, eGeoAttribClassPrimitive, fieldDesc)) {
        for (std::size_t i = 0; i < primOffsets->size(); ++i) {
            field->setString((*primOffsets)[i], grids[i].field);
        }
    }

    return true;
}

ReadElementCounts
elementCountsOf(const PrimTopology& topology)
{
    ReadElementCounts counts;
    counts.points = topology.points.size();
    if (!topology.counts.empty()) {
        counts.vertices = topology.indices.size();
        counts.primitives = topology.counts.size();
    }

    return counts;
}

std::optional<GeoAttribClassEnum>
interpolationClass(const TfToken& interpolation,
                   const UsdPrim& prim)
{
    const bool isPoints = prim.IsA<UsdGeomPoints>();
    if (interpolation == UsdGeomTokens->uniform && !isPoints) {
        return eGeoAttribClassPrimitive;
    }
    if (interpolation == UsdGeomTokens->vertex || interpolation == UsdGeomTokens->varying || (interpolation == UsdGeomTokens->faceVarying && prim.IsA<UsdGeomBasisCurves>())) {
        return eGeoAttribClassPoint;
    }
    if (interpolation == UsdGeomTokens->faceVarying && prim.IsA<UsdGeomMesh>()) {
        return eGeoAttribClassVertex;
    }

    return std::nullopt;
}

struct GatherElements {
    template <class T>
    VtValue operator()(const VtArray<T>& values,
                       const VtIntArray& indices,
                       std::size_t elementSize) const
    {
        VtArray<T> gathered(indices.size() * elementSize);
        T* out = gathered.data();
        for (const int index : indices) {
            if ((index < 0) || (std::size_t(index) * elementSize + elementSize > values.size())) {
                return VtValue();
            }
            out = std::copy_n(values.cdata() + std::size_t(index) * elementSize, elementSize, out);
        }

        return VtValue(gathered);
    }

    template <class T>
    VtValue operator()(const T& /*value*/,
                       const VtIntArray& /*indices*/,
                       std::size_t /*elementSize*/) const
    {
        return VtValue();
    }
};

// A custom attribute has no interpolation, so its element count decides its class: points, then
// vertices, then primitives, else the detail.
GeoAttribClassEnum
customAttributeClass(const VtValue& value,
                     const ReadElementCounts& counts)
{
    if (!value.IsArrayValued()) {
        return eGeoAttribClassDetail;
    }
    const std::size_t n = value.GetArraySize();
    if (n == 0) {
        return eGeoAttribClassDetail;
    }
    if (n == counts.points) {
        return eGeoAttribClassPoint;
    }
    if (n == counts.vertices) {
        return eGeoAttribClassVertex;
    }
    if (n == counts.primitives) {
        return eGeoAttribClassPrimitive;
    }

    return eGeoAttribClassDetail;
}

// Halves widths into pscale radii, keeping double widths double so they read as a double
// pscale; returns the type the halved value holds.
SdfValueTypeName
widthsToRadii(VtValue* value)
{
    if (value->IsHolding<VtDoubleArray>()) {
        VtDoubleArray radii = value->UncheckedGet<VtDoubleArray>();
        for (std::size_t i = 0; i < radii.size(); ++i) {
            radii[i] *= 0.5;
        }
        *value = VtValue(radii);

        return SdfValueTypeNames->DoubleArray;
    }
    *value = VtValue::Cast<VtFloatArray>(*value);
    if (value->IsHolding<VtFloatArray>()) {
        VtFloatArray radii = value->UncheckedGet<VtFloatArray>();
        for (std::size_t i = 0; i < radii.size(); ++i) {
            radii[i] *= 0.5f;
        }
        *value = VtValue(radii);
    }

    return SdfValueTypeNames->FloatArray;
}

struct ConstantRead {
    std::string name;
    std::string property;
    SdfValueTypeName typeName;
    int elementSize = 1;
    VtValue value;
    bool nonTransforming = false;
    bool dict = false;
};

// The one place that decides which values of a prim are constants, so that the Primitive If
// Different decision weighs exactly what geoUsdReadPrim() then reads.
std::vector<ConstantRead>
collectConstants(const UsdPrim& prim,
                 UsdTimeCode time,
                 const GeoUsdReadOptions& options,
                 const ReadElementCounts& counts)
{
    std::vector<ConstantRead> constants;
    const bool isCurves = prim.IsA<UsdGeomBasisCurves>();
    const bool isPoints = prim.IsA<UsdGeomPoints>();
    const UsdGeomPrimvarsAPI primvars(prim);
    const std::vector<UsdGeomPrimvar> primvarList = options.importInheritedPrimvars ? primvars.FindPrimvarsWithInheritance() : primvars.GetPrimvarsWithValues();
    for (const UsdGeomPrimvar& pv : primvarList) {
        const std::string usdName = pv.GetPrimvarName().GetString();
        if (pv.GetInterpolation() != UsdGeomTokens->constant || !pv.HasValue() || !geoNameMatchesPattern(options.importPrimvars, usdName)) {
            continue;
        }
        ConstantRead c;
        if (!pv.ComputeFlattened(&c.value, time)) {
            continue;
        }
        c.name = geoUsdPrimvarAttributeName(usdName, options);
        c.property = pv.GetName().GetString();
        c.typeName = pv.GetTypeName();
        c.elementSize = pv.GetElementSize();
        c.nonTransforming = geoNameMatchesPattern(options.nonTransformingPrimvars, usdName);
        c.dict = isDictPrimvar(pv);
        constants.push_back(std::move(c));
    }
    if (!options.importAttributes.empty()) {
        for (const UsdAttribute& attribute : prim.GetAuthoredAttributes()) {
            const std::string name = attribute.GetName().GetString();
            if (!isCustomReadable(attribute) || !geoNameMatchesPattern(options.importAttributes, name)) {
                continue;
            }
            ConstantRead c;
            if (!attribute.Get(&c.value, time) || customAttributeClass(c.value, counts) != eGeoAttribClassDetail) {
                continue;
            }
            c.name = name;
            c.property = name;
            c.typeName = attribute.GetTypeName();
            constants.push_back(std::move(c));
        }
    }
    const UsdGeomPointBased pointBased(prim);
    const UsdAttribute normals = pointBased.GetNormalsAttr();
    if (normals.HasAuthoredValue() && pointBased.GetNormalsInterpolation() == UsdGeomTokens->constant) {
        ConstantRead c;
        if (normals.Get(&c.value, time)) {
            c.name = "N";
            c.property = UsdGeomTokens->normals.GetString();
            c.typeName = normals.GetTypeName();
            constants.push_back(std::move(c));
        }
    }
    if (isCurves || isPoints) {
        const UsdAttribute widths = isCurves ? UsdGeomCurves(prim).GetWidthsAttr() : UsdGeomPoints(prim).GetWidthsAttr();
        const TfToken interpolation = isCurves ? UsdGeomCurves(prim).GetWidthsInterpolation() : UsdGeomPoints(prim).GetWidthsInterpolation();
        ConstantRead c;
        if (widths.HasAuthoredValue() && interpolation == UsdGeomTokens->constant && widths.Get(&c.value, time)) {
            c.name = "pscale";
            c.property = UsdGeomTokens->widths.GetString();
            c.typeName = widthsToRadii(&c.value);
            constants.push_back(std::move(c));
        }
    }

    return constants;
}

// Flattening carries a direction constant into world space, so two prims with one local value
// but different rotations end up with different values and must not share the detail.
VtValue
worldValueOf(const ConstantRead& c,
             const GfMatrix4d& world)
{
    const GeoUsdType* type = findReadType(c.typeName.GetScalarType());
    if (c.nonTransforming || !type || type->tupleSize != 3 || c.elementSize > 1 || !isDirection(type->typeInfo) || (type->storage != eGeoStorageFloat32 && type->storage != eGeoStorageFloat64)) {
        return c.value;
    }
    std::vector<std::uint64_t> flat;
    std::size_t count = 0;
    if (!type->unpack(c.value, &flat, &count)) {
        return c.value;
    }
    carryDirections(flat.data(), type->storage, count, directionMatrix(world, type->typeInfo), type->typeInfo);
    VtVec3dArray carried(count);
    for (std::size_t i = 0; i < count; ++i) {
        if (type->storage == eGeoStorageFloat32) {
            const float* f = reinterpret_cast<const float*>(flat.data()) + i * 3;
            carried[i] = GfVec3d(f[0], f[1], f[2]);
        } else {
            const double* d = reinterpret_cast<const double*>(flat.data()) + i * 3;
            carried[i] = GfVec3d(d[0], d[1], d[2]);
        }
    }

    return VtValue(carried);
}

} // namespace

bool
geoUsdReadPrim(const UsdPrim& prim,
               UsdTimeCode time,
               const GfMatrix4d* worldTransform,
               GeoDetailBuilder& builder,
               std::vector<std::string>* warnings,
               std::string* errorMessage,
               const GeoVDBAbortFunc& aborted)
{
    return geoUsdReadPrim(prim, time, worldTransform, GeoUsdReadOptions(), builder, warnings, errorMessage, aborted);
}

void
geoUsdReadValue(GeoDetailBuilder& builder,
                GeoAttribClassEnum cls,
                const std::string& name,
                const SdfValueTypeName& typeName,
                int elementSize,
                const VtValue& value,
                const std::vector<std::size_t>& offsets,
                bool nonTransforming,
                const std::string& context,
                std::vector<std::string>* warnings,
                bool broadcast)
{
    ReadTarget target { builder, warnings, context };
    readValue(target, cls, name, typeName, elementSize, value, offsets, nonTransforming, broadcast);
}

std::string
geoUsdPrimvarAttributeName(const std::string& usdName,
                           const GeoUsdReadOptions& options)
{
    if (usdName == "st" && options.translateStToUv) {
        return "uv";
    }
    if (usdName == "displayColor") {
        return "Cd";
    }

    return usdName;
}

bool
geoUsdConstantStaysOnDetail(const std::string& name,
                            const SdfValueTypeName& typeName,
                            const GeoUsdReadOptions& options)
{
    // A bool value can only be read as a group, which the detail cannot hold.
    if (typeName.GetScalarType() == SdfValueTypeNames->Bool) {
        return false;
    }

    return options.detailConstants && options.detailConstants->count(name) != 0;
}

std::optional<std::map<std::string, VtValue>>
geoUsdReadConstants(const UsdPrim& prim,
                    UsdTimeCode time,
                    const GfMatrix4d* worldTransform,
                    const GeoUsdReadOptions& options)
{
    PrimTopology topology;
    std::string error;
    if (!readTopology(prim, time, &topology, &error)) {
        return std::nullopt;
    }
    std::map<std::string, VtValue> constants;
    for (const ConstantRead& c : collectConstants(prim, time, options, elementCountsOf(topology))) {
        constants[c.name] = worldTransform ? worldValueOf(c, *worldTransform) : c.value;
    }

    return constants;
}

std::set<std::string>
geoUsdSharedConstants(const std::vector<std::map<std::string, VtValue>>& perPrim)
{
    std::set<std::string> shared;
    if (perPrim.empty()) {
        return shared;
    }
    for (const auto& [name, value] : perPrim.front()) {
        bool same = true;
        for (std::size_t i = 1; same && i < perPrim.size(); ++i) {
            const auto found = perPrim[i].find(name);
            same = found != perPrim[i].end() && found->second == value;
        }
        if (same) {
            shared.insert(name);
        }
    }

    return shared;
}

std::optional<std::map<std::string, GeoUsdReadClass>>
geoUsdReadClasses(const UsdPrim& prim,
                  UsdTimeCode time,
                  const GeoUsdReadOptions& options)
{
    PrimTopology topology;
    std::string error;
    if (!readTopology(prim, time, &topology, &error)) {
        return std::nullopt;
    }
    const bool isPoints = prim.IsA<UsdGeomPoints>();
    std::map<std::string, GeoUsdReadClass> classes;
    // Several properties read under one name (st and uv, normals and primvars:N) would each
    // land on their own class, so the prim reads them all into the finest, as across prims.
    const auto add = [&](const std::string& name, GeoAttribClassEnum cls, const std::string& property) {
        const auto [found, inserted] = classes.try_emplace(name);
        GeoUsdReadClass& entry = found->second;
        if (!inserted && (entry.cls != cls)) {
            entry.mixed = true;
            if (entry.cls == eGeoAttribClassDetail) {
                entry.cls = cls;
            } else if ((cls == eGeoAttribClassVertex) || ((cls != eGeoAttribClassDetail) && (entry.cls != eGeoAttribClassVertex))) {
                entry.cls = eGeoAttribClassVertex;
            }
        } else if (inserted) {
            entry.cls = cls;
        }
        entry.points = isPoints;
        entry.properties.insert(property);
    };
    const auto addInterpolated = [&](const std::string& name, const TfToken& interpolation, const std::string& property) {
        if (interpolation == UsdGeomTokens->constant) {
            add(name, eGeoAttribClassDetail, property);
        } else if (const std::optional<GeoAttribClassEnum> cls = interpolationClass(interpolation, prim)) {
            add(name, *cls, property);
        }
    };
    const UsdGeomPrimvarsAPI primvars(prim);
    const std::vector<UsdGeomPrimvar> primvarList = options.importInheritedPrimvars ? primvars.FindPrimvarsWithInheritance() : primvars.GetPrimvarsWithValues();
    for (const UsdGeomPrimvar& pv : primvarList) {
        const std::string usdName = pv.GetPrimvarName().GetString();
        if (!pv.HasValue() || (pv.GetTypeName().GetScalarType() == SdfValueTypeNames->Bool) || !geoNameMatchesPattern(options.importPrimvars, usdName)) {
            continue;
        }
        addInterpolated(geoUsdPrimvarAttributeName(usdName, options), pv.GetInterpolation(), pv.GetName().GetString());
    }
    if (!options.importAttributes.empty()) {
        const ReadElementCounts counts = elementCountsOf(topology);
        for (const UsdAttribute& attribute : prim.GetAuthoredAttributes()) {
            const std::string name = attribute.GetName().GetString();
            if (!isCustomReadable(attribute) || (attribute.GetTypeName().GetScalarType() == SdfValueTypeNames->Bool) || !geoNameMatchesPattern(options.importAttributes, name)) {
                continue;
            }
            VtValue value;
            if (attribute.Get(&value, time)) {
                add(name, customAttributeClass(value, counts), name);
            }
        }
    }
    const UsdGeomPointBased pointBased(prim);
    if (pointBased.GetNormalsAttr().HasAuthoredValue()) {
        addInterpolated("N", pointBased.GetNormalsInterpolation(), UsdGeomTokens->normals.GetString());
    }
    if (prim.IsA<UsdGeomBasisCurves>() && UsdGeomCurves(prim).GetWidthsAttr().HasAuthoredValue()) {
        addInterpolated("pscale", UsdGeomCurves(prim).GetWidthsInterpolation(), UsdGeomTokens->widths.GetString());
    } else if (isPoints && UsdGeomPoints(prim).GetWidthsAttr().HasAuthoredValue()) {
        addInterpolated("pscale", UsdGeomPoints(prim).GetWidthsInterpolation(), UsdGeomTokens->widths.GetString());
    }
    if (pointBased.GetVelocitiesAttr().HasAuthoredValue()) {
        add("v", eGeoAttribClassPoint, UsdGeomTokens->velocities.GetString());
    }
    if (pointBased.GetAccelerationsAttr().HasAuthoredValue()) {
        add("accel", eGeoAttribClassPoint, UsdGeomTokens->accelerations.GetString());
    }

    return classes;
}

std::vector<std::string>
geoUsdReadAttributeRecord(const std::vector<std::map<std::string, GeoUsdReadClass>>& perPrim)
{
    std::set<std::string> entries;
    for (const auto& classes : perPrim) {
        for (const auto& [name, entry] : classes) {
            for (const std::string& property : entry.properties) {
                entries.insert(property + " " + name);
            }
        }
    }

    return std::vector<std::string>(entries.begin(), entries.end());
}

std::map<std::string, GeoAttribClassEnum>
geoUsdCombineReadClasses(const std::vector<std::map<std::string, GeoUsdReadClass>>& perPrim,
                         const GeoUsdReadOptions& options)
{
    struct Seen {
        bool point = false;
        bool vertex = false;
        bool primitive = false;
        bool onPoints = false;
        bool elsewhere = false;
    };
    std::map<std::string, Seen> seen;
    for (const auto& classes : perPrim) {
        for (const auto& [name, entry] : classes) {
            Seen& s = seen[name];
            s.point = s.point || (entry.cls == eGeoAttribClassPoint);
            s.vertex = s.vertex || (entry.cls == eGeoAttribClassVertex);
            s.primitive = s.primitive || (entry.cls == eGeoAttribClassPrimitive);
            s.onPoints = s.onPoints || entry.points;
            s.elsewhere = s.elsewhere || !entry.points;
        }
    }
    std::map<std::string, GeoAttribClassEnum> combined;
    for (const auto& [name, s] : seen) {
        const bool staysOnDetail = options.detailConstants && options.detailConstants->count(name);
        const GeoAttribClassEnum constantClass = staysOnDetail ? eGeoAttribClassDetail : options.constantClass;
        GeoAttribClassEnum winner = constantClass;
        if (s.vertex || (s.point && s.primitive)) {
            winner = eGeoAttribClassVertex;
        } else if (s.point) {
            winner = eGeoAttribClassPoint;
        } else if (s.primitive) {
            winner = eGeoAttribClassPrimitive;
        }
        if ((winner == eGeoAttribClassPrimitive) && s.onPoints && s.elsewhere) {
            winner = eGeoAttribClassVertex;
        }
        // What each prim would do on its own against what it does under the winner.
        const auto alone = [&](const GeoUsdReadClass& entry) {
            const GeoAttribClassEnum cls = (entry.cls == eGeoAttribClassDetail) ? constantClass : entry.cls;

            return (entry.points && (cls != eGeoAttribClassDetail)) ? eGeoAttribClassPoint : cls;
        };
        const auto together = [&](const GeoUsdReadClass& entry) {
            return (entry.points && (winner != eGeoAttribClassDetail)) ? eGeoAttribClassPoint : winner;
        };
        bool disagree = false;
        for (std::size_t i = 0; (i < perPrim.size()) && !disagree; ++i) {
            const auto found = perPrim[i].find(name);
            disagree = (found != perPrim[i].end()) && (found->second.mixed || (alone(found->second) != together(found->second)));
        }
        if (disagree) {
            combined[name] = winner;
        }
    }

    return combined;
}

bool
geoUsdReadPrim(const UsdPrim& prim,
               UsdTimeCode time,
               const GfMatrix4d* worldTransform,
               const GeoUsdReadOptions& options,
               GeoDetailBuilder& builder,
               std::vector<std::string>* warnings,
               std::string* errorMessage,
               const GeoVDBAbortFunc& aborted)
{
    auto fail = [&](const std::string& message) {
        if (errorMessage) {
            *errorMessage = prim.GetPath().GetString() + ": " + message;
        }

        return false;
    };
    if (prim.IsA<UsdVolVolume>()) {
        std::vector<std::size_t> primOffsets;
        if (!readVolume(prim, time, worldTransform, builder, warnings, aborted, &primOffsets)) {
            return fail("reading the volume was aborted");
        }
        ReadTarget target { builder, warnings, prim.GetPath().GetString() };
        // A VDB primitive's name attribute is its grid's name, which the prim's names must not replace.
        GeoUsdReadOptions volumeOptions = options;
        if (volumeOptions.pathAttribute == kGeoNameAttr) {
            volumeOptions.pathAttribute.clear();
        }
        if (volumeOptions.nameAttribute == kGeoNameAttr) {
            volumeOptions.nameAttribute.clear();
        }
        writeOwnerRecords(target, eGeoAttribClassPrimitive, primOffsets, prim, time, worldTransform, volumeOptions);
        if (options.importMaterialPath && !primOffsets.empty()) {
            const std::string material = boundMaterialPath(prim);
            if (!material.empty()) {
                fillString(target, eGeoAttribClassPrimitive, kGeoUsdMaterialPathAttr, primOffsets.front(), primOffsets.back() + 1, material);
            }
        }

        return true;
    }
    PrimTopology topology;
    std::string topologyError;
    if (!readTopology(prim, time, &topology, &topologyError)) {
        return fail(topologyError);
    }
    const bool isMesh = prim.IsA<UsdGeomMesh>();
    const bool isCurves = prim.IsA<UsdGeomBasisCurves>();
    const bool isPoints = prim.IsA<UsdGeomPoints>();
    if (topology.cubic && warnings) {
        warnings->push_back(prim.GetPath().GetString() + ": cubic curves are read as polylines through their control points");
    }
    const UsdGeomPointBased pointBased(prim);
    const VtVec3fArray& points = topology.points;
    const VtIntArray& counts = topology.counts;
    const VtIntArray& indices = topology.indices;
    const bool asBezier = topology.asBezier;
    const bool bezierClosed = topology.bezierClosed;

    ReadTarget target { builder, warnings, prim.GetPath().GetString() };
    const GeoOffset firstPoint = builder.appendPoints(GeoIndex(points.size()));
    for (std::size_t i = 0; i < points.size(); ++i) {
        GfVec3d p(points[i]);
        if (worldTransform) {
            p = worldTransform->Transform(p);
        }
        builder.setPointPosition(firstPoint + GeoOffset(i), p[0], p[1], p[2]);
    }
    std::vector<std::size_t> pointOffsets(points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        pointOffsets[i] = std::size_t(firstPoint + GeoOffset(i));
    }
    std::vector<std::size_t> primOffsets;
    std::vector<std::size_t> vertexOffsets;
    if (!counts.empty()) {
        const GeoOffset firstVertex = builder.detail().vertexMap().offsetSize();
        std::vector<GeoOffset> corners(indices.size());
        for (std::size_t i = 0; i < indices.size(); ++i) {
            corners[i] = firstPoint + GeoOffset(indices[i]);
        }
        const std::vector<std::int32_t> vertexCounts(counts.begin(), counts.end());
        const GeoOffset firstPrim = asBezier
            ? builder.appendBezierCurves(kGeoBezierDefaultOrder, bezierClosed, vertexCounts, corners)
            : builder.appendPrimitives(isMesh ? eGeoPrimitivePolygon : eGeoPrimitivePolyline, vertexCounts, corners);
        primOffsets.resize(counts.size());
        for (std::size_t i = 0; i < counts.size(); ++i) {
            primOffsets[i] = std::size_t(firstPrim + GeoOffset(i));
        }
        vertexOffsets.resize(indices.size());
        for (std::size_t i = 0; i < indices.size(); ++i) {
            vertexOffsets[i] = std::size_t(firstVertex + GeoOffset(i));
        }
    }
    // What the prim becomes is named and marked on its primitives, or on its points for a
    // points prim, which has no primitives.
    const GeoAttribClassEnum ownerClass = isPoints ? eGeoAttribClassPoint : eGeoAttribClassPrimitive;
    const std::vector<std::size_t>& ownerOffsets = isPoints ? pointOffsets : primOffsets;
    writeOwnerRecords(target, ownerClass, ownerOffsets, prim, time, worldTransform, options);
    if (options.importMaterialPath && !ownerOffsets.empty()) {
        // Faces of a subset with its own binding take the subset's material; the rest the prim's.
        std::vector<std::string> materials(ownerOffsets.size(), boundMaterialPath(prim));
        if (isMesh) {
            for (const UsdGeomSubset& subset : UsdShadeMaterialBindingAPI(prim).GetMaterialBindSubsets()) {
                const std::string material = boundMaterialPath(subset.GetPrim());
                if (material.empty()) {
                    continue;
                }
                VtIntArray members;
                subset.GetIndicesAttr().Get(&members, time);
                for (int i : members) {
                    if (i >= 0 && std::size_t(i) < materials.size()) {
                        materials[std::size_t(i)] = material;
                    }
                }
            }
        }
        if (std::any_of(materials.begin(), materials.end(), [](const std::string& m) { return !m.empty(); })) {
            GeoAttributeDesc materialDesc;
            materialDesc.name = kGeoUsdMaterialPathAttr;
            materialDesc.storage = eGeoStorageString;
            if (GeoAttribute* a = writableAttribute(target, ownerClass, materialDesc)) {
                for (std::size_t i = 0; i < ownerOffsets.size(); ++i) {
                    a->setString(ownerOffsets[i], materials[i]);
                }
            }
        }
    }
    const std::vector<std::size_t> detailOffsets { 0 };
    std::vector<std::string> detailNames;
    const auto recordRead = [&](const std::string& property, const std::string& name, bool written) {
        if (written && options.readAttributes) {
            options.readAttributes->insert(property + " " + name);
        }
    };

    const auto combinedClass = [&](const std::string& name) -> std::optional<GeoAttribClassEnum> {
        if (!options.attributeClasses) {
            return std::nullopt;
        }
        const auto it = options.attributeClasses->find(name);

        return it == options.attributeClasses->end() ? std::nullopt : std::optional<GeoAttribClassEnum>(it->second);
    };
    auto constantFor = [&](const std::string& name, const SdfValueTypeName& typeName, GeoAttribClassEnum* cls) -> const std::vector<std::size_t>* {
        *cls = options.constantClass;
        const std::optional<GeoAttribClassEnum> combined = (typeName.GetScalarType() == SdfValueTypeNames->Bool) ? std::nullopt : combinedClass(name);
        if (combined) {
            *cls = *combined;
        } else if (geoUsdConstantStaysOnDetail(name, typeName, options)) {
            *cls = eGeoAttribClassDetail;
        }
        if (isPoints && *cls != eGeoAttribClassDetail) {
            *cls = eGeoAttribClassPoint;
        }
        switch (*cls) {
        case eGeoAttribClassPoint:
            return &pointOffsets;
        case eGeoAttribClassVertex:
            return &vertexOffsets;
        case eGeoAttribClassPrimitive:
            return &primOffsets;
        default:
            *cls = eGeoAttribClassDetail;

            return &detailOffsets;
        }
    };
    auto readConstant = [&](const ConstantRead& c) {
        GeoAttribClassEnum cls = eGeoAttribClassDetail;
        const std::vector<std::size_t>* offsets = constantFor(c.name, c.typeName, &cls);
        if (offsets->empty()) {
            const char* elements = cls == eGeoAttribClassPrimitive ? "primitives" : (cls == eGeoAttribClassVertex ? "vertices" : "points");
            target.warn("the constant " + c.name + " is skipped: the prim has no " + elements + " to promote it onto");

            return;
        }
        if (c.dict) {
            VtValue value = c.value;
            if ((cls != eGeoAttribClassDetail) && value.IsHolding<VtStringArray>() && (value.UncheckedGet<VtStringArray>().size() == 1)) {
                value = VtValue(VtStringArray(offsets->size(), value.UncheckedGet<VtStringArray>().front()));
            }
            recordRead(c.property, c.name, readDictPrimvar(target, cls, c.name, value, *offsets));

            return;
        }
        recordRead(c.property, c.name, readValue(target, cls, c.name, c.typeName, c.elementSize, c.value, *offsets, c.nonTransforming, cls != eGeoAttribClassDetail));
        if (cls == eGeoAttribClassDetail) {
            detailNames.push_back(c.name);
        }
    };

    const auto offsetsOf = [&](GeoAttribClassEnum cls) -> const std::vector<std::size_t>* {
        switch (cls) {
        case eGeoAttribClassPoint:
            return &pointOffsets;
        case eGeoAttribClassVertex:
            return &vertexOffsets;
        case eGeoAttribClassPrimitive:
            return &primOffsets;
        case eGeoAttribClassDetail:
            break;
        }

        return &detailOffsets;
    };
    auto classFor = [&](const TfToken& interpolation, GeoAttribClassEnum* cls) -> const std::vector<std::size_t>* {
        const std::optional<GeoAttribClassEnum> found = interpolationClass(interpolation, prim);
        if (!found) {
            return nullptr;
        }
        *cls = *found;

        return offsetsOf(*cls);
    };
    // Point and primitive values the other prims need on vertices are copied to the corners
    // before they are written, so that this prim's elements never hold the vertices' defaults.
    const auto spreadToVertices = [&](const std::string& name, int elementSize, GeoAttribClassEnum* cls, const std::vector<std::size_t>** offsets, VtValue* value) {
        const std::optional<GeoAttribClassEnum> combined = combinedClass(name);
        if (isPoints || !combined || (*combined != eGeoAttribClassVertex) || (*cls == eGeoAttribClassVertex) || (*cls == eGeoAttribClassDetail) || (*offsets)->empty() || vertexOffsets.empty()) {
            return;
        }
        const std::size_t first = (*offsets)->front();
        const std::vector<std::size_t> sources = geoVertexSourceOffsets(builder.detail(), *cls, std::span<const std::size_t>(vertexOffsets.data(), vertexOffsets.size()));
        VtIntArray local(sources.size());
        for (std::size_t i = 0; i < sources.size(); ++i) {
            local[i] = int(sources[i] - first);
        }
        *value = VtVisitValue(*value, GatherElements(), local, std::size_t(std::max(1, elementSize)));
        *cls = eGeoAttribClassVertex;
        *offsets = &vertexOffsets;
    };

    readDictCustomData(target, prim, primOffsets);

    const UsdGeomPrimvarsAPI primvars(prim);
    // Inherited primvars come with the prim's own, which override an ancestor's of the same name.
    const std::vector<UsdGeomPrimvar> primvarList = options.importInheritedPrimvars ? primvars.FindPrimvarsWithInheritance() : primvars.GetPrimvarsWithValues();
    for (const UsdGeomPrimvar& pv : primvarList) {
        const std::string usdName = pv.GetPrimvarName().GetString();
        if (pv.GetInterpolation() == UsdGeomTokens->constant || !pv.HasValue() || !geoNameMatchesPattern(options.importPrimvars, usdName)) {
            continue;
        }
        VtValue value;
        if (!pv.ComputeFlattened(&value, time)) {
            continue;
        }
        const std::string name = geoUsdPrimvarAttributeName(usdName, options);
        const bool nonTransforming = geoNameMatchesPattern(options.nonTransformingPrimvars, usdName);
        GeoAttribClassEnum cls = eGeoAttribClassDetail;
        const std::vector<std::size_t>* offsets = classFor(pv.GetInterpolation(), &cls);
        if (!offsets) {
            target.warn("the primvar " + name + " has an interpolation geometry cannot hold and is skipped");
            continue;
        }
        if (pv.GetTypeName().GetScalarType() != SdfValueTypeNames->Bool) {
            spreadToVertices(name, pv.GetElementSize(), &cls, &offsets, &value);
        }
        if (isDictPrimvar(pv)) {
            recordRead(pv.GetName().GetString(), name, readDictPrimvar(target, cls, name, value, *offsets));
            continue;
        }
        recordRead(pv.GetName().GetString(), name, readValue(target, cls, name, pv.GetTypeName(), pv.GetElementSize(), value, *offsets, nonTransforming));
    }
    const ReadElementCounts elementCounts { pointOffsets.size(), vertexOffsets.size(), primOffsets.size() };
    if (!options.importAttributes.empty()) {
        for (const UsdAttribute& attribute : prim.GetAuthoredAttributes()) {
            const std::string name = attribute.GetName().GetString();
            if (!isCustomReadable(attribute) || !geoNameMatchesPattern(options.importAttributes, name)) {
                continue;
            }
            VtValue value;
            if (!attribute.Get(&value, time)) {
                continue;
            }
            GeoAttribClassEnum cls = customAttributeClass(value, elementCounts);
            if (cls == eGeoAttribClassDetail) {
                continue;
            }
            const std::vector<std::size_t>* offsets = offsetsOf(cls);
            if (attribute.GetTypeName().GetScalarType() != SdfValueTypeNames->Bool) {
                spreadToVertices(name, 1, &cls, &offsets, &value);
            }
            recordRead(name, name, readValue(target, cls, name, attribute.GetTypeName(), 1, value, *offsets));
        }
    }

    const UsdAttribute normals = pointBased.GetNormalsAttr();
    if (normals.HasAuthoredValue() && pointBased.GetNormalsInterpolation() != UsdGeomTokens->constant) {
        VtValue value;
        normals.Get(&value, time);
        GeoAttribClassEnum cls = eGeoAttribClassPoint;
        if (const std::vector<std::size_t>* offsets = classFor(pointBased.GetNormalsInterpolation(), &cls)) {
            spreadToVertices("N", 1, &cls, &offsets, &value);
            recordRead(UsdGeomTokens->normals.GetString(), "N", readValue(target, cls, "N", normals.GetTypeName(), 1, value, *offsets));
        }
    }
    for (const ConstantRead& c : collectConstants(prim, time, options, elementCounts)) {
        readConstant(c);
    }
    const std::pair<UsdAttribute, const char*> motion[] = {
        { pointBased.GetVelocitiesAttr(), "v" },
        { pointBased.GetAccelerationsAttr(), "accel" },
    };
    for (const auto& [attribute, name] : motion) {
        if (attribute.HasAuthoredValue()) {
            VtValue value;
            attribute.Get(&value, time);
            recordRead(attribute.GetName().GetString(), name, readValue(target, eGeoAttribClassPoint, name, attribute.GetTypeName(), 1, value, pointOffsets));
        }
    }
    if (worldTransform) {
        // The detail element is shared by every prim read, so only what this prim wrote to it moves.
        const std::pair<GeoAttribClassEnum, const std::vector<std::size_t>*> classes[] = {
            { eGeoAttribClassPoint, &pointOffsets },
            { eGeoAttribClassVertex, &vertexOffsets },
            { eGeoAttribClassPrimitive, &primOffsets },
            { eGeoAttribClassDetail, &detailOffsets },
        };
        for (const auto& [cls, offsets] : classes) {
            if (offsets->empty()) {
                continue;
            }
            std::vector<std::string> names;
            const GeoDetail& d = builder.detail();
            for (std::size_t i = 0; i < d.attributeCount(cls); ++i) {
                const GeoAttribute& a = d.attribute(cls, i);
                if (!a.isArray() && (a.tupleSize() == 3) && isDirection(a.typeInfo()) && ((cls != eGeoAttribClassDetail) || (std::find(detailNames.begin(), detailNames.end(), a.name()) != detailNames.end()))) {
                    names.push_back(a.name());
                }
            }
            for (const std::string& name : names) {
                GeoAttribute* a = builder.attributeForWriting(cls, name);
                if (!a) {
                    continue;
                }
                const GfMatrix4d directions = directionMatrix(*worldTransform, a->typeInfo());
                for (std::size_t off : *offsets) {
                    if (a->storage() == eGeoStorageFloat32) {
                        float v[3];
                        a->getTuple<float>(off, std::span<float>(v, 3));
                        carryDirections(v, eGeoStorageFloat32, 1, directions, a->typeInfo());
                        a->setTuple<float>(off, std::span<const float>(v, 3));
                    } else if (a->storage() == eGeoStorageFloat64) {
                        double v[3];
                        a->getTuple<double>(off, std::span<double>(v, 3));
                        carryDirections(v, eGeoStorageFloat64, 1, directions, a->typeInfo());
                        a->setTuple<double>(off, std::span<const double>(v, 3));
                    }
                }
            }
        }
    }
    if (isCurves || isPoints) {
        const UsdAttribute widths = isCurves ? UsdGeomCurves(prim).GetWidthsAttr() : UsdGeomPoints(prim).GetWidthsAttr();
        const TfToken interpolation = isCurves ? UsdGeomCurves(prim).GetWidthsInterpolation() : UsdGeomPoints(prim).GetWidthsInterpolation();
        if (widths.HasAuthoredValue() && interpolation != UsdGeomTokens->constant) {
            VtValue value;
            widths.Get(&value, time);
            const SdfValueTypeName widthsType = widthsToRadii(&value);
            GeoAttribClassEnum cls = eGeoAttribClassPoint;
            if (const std::vector<std::size_t>* offsets = classFor(interpolation, &cls)) {
                spreadToVertices("pscale", 1, &cls, &offsets, &value);
                recordRead(UsdGeomTokens->widths.GetString(), "pscale", readValue(target, cls, "pscale", widthsType, 1, value, *offsets));
            }
        }
    }
    if (isMesh) {
        for (const UsdGeomSubset& subset : UsdGeomSubset::GetAllGeomSubsets(UsdGeomImageable(prim))) {
            TfToken elementType;
            subset.GetElementTypeAttr().Get(&elementType, time);
            if (elementType != UsdGeomTokens->face) {
                target.warn("the subset " + subset.GetPrim().GetName().GetString() + " is not a face subset and is skipped");
                continue;
            }
            VtIntArray members;
            subset.GetIndicesAttr().Get(&members, time);
            GeoElementGroup& group = builder.addGroup(eGeoAttribClassPrimitive, subset.GetPrim().GetName().GetString());
            for (int i : members) {
                if (i >= 0 && std::size_t(i) < primOffsets.size()) {
                    group.add(GeoOffset(primOffsets[std::size_t(i)]));
                }
            }
        }
    }

    return true;
}

GeoUsdDetailPaths
geoUsdDetailPaths(const GeoDetail& d,
                  const GeoUsdConvertOptions& options)
{
    GeoUsdDetailPaths out;
    std::unordered_set<SdfPath, SdfPath::Hash> seen;
    std::unordered_map<SdfPath, std::size_t, SdfPath::Hash> pathIndex;
    const auto add = [&](const SdfPath& path, bool source, bool fromUsd) {
        if (path.IsEmpty()) {
            return;
        }
        if (seen.insert(path).second) {
            if (source) {
                out.sourcePaths.push_back(path);
            } else {
                pathIndex.emplace(path, out.paths.size());
                out.paths.push_back(path);
                out.pathsFromUsd.push_back(0);
            }
        }
        if (fromUsd) {
            const auto it = pathIndex.find(path);
            if (it != pathIndex.end()) {
                out.pathsFromUsd[it->second] = 1;
            }
        }
    };
    const SdfPath root = (options.rootPath.IsAbsolutePath() && options.rootPath.IsPrimPath()) ? options.rootPath : SdfPath("/geo");
    add(root, false, false);
    const DetailRoots roots = detailRoots(d);

    {
        const GeoAttribute* primitiveSource = usdSourceAttribute(d, eGeoAttribClassPrimitive);
        const std::vector<const GeoAttribute*> primitivePathAttributes = pathAttributes(d, eGeoAttribClassPrimitive, options.pathAttributes, nullptr);
        PathResolver primitivePath(primitivePathAttributes, root, options.prefixAbsolutePaths, roots.relativeBase);
        PathResolver volumePath(volumePathAttributes(primitivePathAttributes), root, options.prefixAbsolutePaths, roots.relativeBase);
        forEachLive(d.primitiveMap(), [&](GeoOffset off) {
            if (d.primitiveType(off) == eGeoPrimitivePackedUSD) {
                if (options.packedUsdPrimitives == eGeoUsdPackedUsdIgnore) {
                    return;
                }
                const SdfPath source(std::string(geoPackedUSDPath(d, off)));
                if (!source.IsEmpty() && source.IsAbsolutePath() && source.IsPrimPath()) {
                    add(source, true, false);
                }

                return;
            }
            PathResolver& resolver = (d.primitiveType(off) == eGeoPrimitiveVDB) ? volumePath : primitivePath;
            if (!resolver.empty()) {
                const SdfPath path = resolver(off);
                add(path, false, namesSource(primitiveSource, std::size_t(off), path));
            }
        });
    }

    PathResolver pointPath(pathAttributes(d, eGeoAttribClassPoint, options.pathAttributes, nullptr), root, options.prefixAbsolutePaths, roots.relativeBase);
    if (!pointPath.empty()) {
        const GeoAttribute* pointSource = usdSourceAttribute(d, eGeoAttribClassPoint);
        forEachLive(d.pointMap(), [&](GeoOffset off) {
            const SdfPath path = pointPath(off);
            add(path, false, namesSource(pointSource, std::size_t(off), path));
        });
    }

    {
        std::set<SdfPath> parents { root };
        for (const SdfPath& path : out.paths) {
            if (path != root) {
                parents.insert(path.GetParentPath());
            }
        }
        out.siblingParents.assign(parents.begin(), parents.end());
    }

    out.removedAttributes = removedReadAttributes(d, options);
    if ((options.mode == eGeoUsdModeEditSourcePrims) && options.deactivateRemovedPrimitives) {
        const GeoAttribute* read = d.findAttribute(eGeoAttribClassDetail, kGeoUsdReadPrimsAttr);
        if (read && (read->storage() == eGeoStorageString) && read->isArray() && (d.elementOffsetSize(eGeoAttribClassDetail) > 0)) {
            std::vector<std::string> listed;
            read->getStringArray(0, listed);
            std::set<SdfPath> unique;
            for (const std::string& text : listed) {
                if (SdfPath::IsValidPathString(text) && SdfPath(text).IsAbsolutePath() && SdfPath(text).IsPrimPath() && !seen.count(SdfPath(text))) {
                    unique.insert(SdfPath(text));
                }
            }
            out.readPrims.assign(unique.begin(), unique.end());
        }
    }

    if (options.bindMaterials) {
        std::set<std::string> seenTargets;
        const auto addTargets = [&](GeoAttribClassEnum cls, const GeoIndexMap& map) {
            const GeoAttribute* a = d.findAttribute(cls, kGeoUsdMaterialPathAttr);
            if (!a || a->storage() != eGeoStorageString || a->tupleSize() != 1 || a->isArray()) {
                return;
            }
            forEachLive(map, [&](GeoOffset off) {
                const std::string text(a->getString(std::size_t(off)));
                if (text.empty() || !seenTargets.insert(text).second) {
                    return;
                }
                if (SdfPath::IsValidPathString(text) && SdfPath(text).IsAbsolutePath() && SdfPath(text).IsPrimPath()) {
                    out.materialTargets.push_back(SdfPath(text));
                }
            });
        };
        addTargets(eGeoAttribClassPrimitive, d.primitiveMap());
        addTargets(eGeoAttribClassPoint, d.pointMap());
    }

    return out;
}

SdfPath
geoUsdPlacedPath(const SdfPath& requested,
                 const SdfPath& root,
                 const GeoUsdInputScene* scene,
                 bool fromUsd,
                 GeoUsdPlacementEnum* placement)
{
    GeoUsdPlacementEnum why = eGeoUsdPlacedAsRequested;
    if (scene && !requested.IsEmpty() && !requested.HasPrefix(root)) {
        const bool onInput = scene->find(requested) != nullptr;
        if (fromUsd && !onInput) {
            why = eGeoUsdPlacedSourceGone;
        }
    }
    if (placement) {
        *placement = why;
    }

    return (why == eGeoUsdPlacedAsRequested) ? requested : root.AppendPath(requested.MakeRelativePath(SdfPath::AbsoluteRootPath()));
}

GeoUsdInputSceneConstPtr
geoUsdCaptureInputScene(const UsdStageRefPtr& stage,
                        UsdTimeCode time,
                        const std::vector<SdfPath>& paths,
                        const std::vector<SdfPath>& transformOnly,
                        const std::vector<SdfPath>& materialTargets,
                        const std::vector<SdfPath>& siblingParents,
                        const std::vector<TfToken>& blockable)
{
    auto scene = std::make_shared<GeoUsdInputScene>();
    if (!stage) {
        return scene;
    }
    UsdGeomXformCache xforms(time);
    const auto capture = [&](const UsdPrim& prim) -> GeoUsdInputPrim& {
        const auto it = scene->prims.find(prim.GetPath());
        if (it != scene->prims.end()) {
            return it->second;
        }
        GeoUsdInputPrim input;
        input.typeName = prim.GetTypeName();
        bool resets = false;
        const GfMatrix4d local = xforms.GetLocalTransformation(prim, &resets);
        input.resetsXformStack = resets;
        input.parentWorld = resets ? GfMatrix4d(1.) : xforms.GetParentToWorldTransform(prim);
        input.world = local * input.parentWorld;

        return scene->prims.emplace(prim.GetPath(), std::move(input)).first->second;
    };
    std::unordered_set<SdfPath, SdfPath::Hash> walked;
    const auto walk = [&](const SdfPath& start) {
        for (SdfPath at = start; !at.IsEmpty() && at != SdfPath::AbsoluteRootPath(); at = at.GetParentPath()) {
            if (!walked.insert(at).second) {
                return;
            }
            // A pruned (inactive) prim is not on the stage for the override to land on.
            const UsdPrim prim = stage->GetPrimAtPath(at);
            if (prim && prim.IsActive()) {
                capture(prim);
            }
        }
    };
    for (const SdfPath& path : transformOnly) {
        walk(path);
    }
    const std::unordered_set<SdfPath, SdfPath::Hash> skipValues(transformOnly.begin(), transformOnly.end());
    for (const SdfPath& path : paths) {
        walk(path);
        const UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim || !prim.IsActive() || skipValues.count(path)) {
            continue;
        }
        GeoUsdInputPrim& input = capture(prim);
        if (prim.IsA<UsdVolVolume>()) {
            for (const auto& [name, target] : UsdVolVolume(prim).GetFieldPaths()) {
                const UsdPrim field = stage->GetPrimAtPath(target);
                if (field && field.IsA<UsdVolOpenVDBAsset>()) {
                    input.fields.emplace_back(name, target);
                }
            }
        }
        for (const TfToken& name : { UsdGeomTokens->points, UsdGeomTokens->extent, UsdGeomTokens->normals, UsdGeomTokens->widths,
                                     UsdGeomTokens->velocities, UsdGeomTokens->accelerations, UsdGeomTokens->faceVertexCounts, UsdGeomTokens->faceVertexIndices, UsdGeomTokens->curveVertexCounts,
                                     UsdGeomTokens->subdivisionScheme }) {
            const UsdAttribute attribute = prim.GetAttribute(name);
            VtValue value;
            if (attribute && attribute.Get(&value, time)) {
                input.values[name] = value;
            }
        }
        for (const UsdAttribute& attribute : prim.GetAuthoredAttributes()) {
            if (!UsdGeomPrimvar::IsPrimvar(attribute) && attribute.HasAuthoredValue()) {
                input.authored.insert(attribute.GetName());
            }
        }
        if (const UsdGeomPointBased pointBased = UsdGeomPointBased(prim)) {
            if (input.values.count(UsdGeomTokens->normals)) {
                input.interpolations[UsdGeomTokens->normals] = pointBased.GetNormalsInterpolation();
            }
        }
        if (input.values.count(UsdGeomTokens->widths)) {
            TfToken widths;
            if (const UsdGeomCurves curves = UsdGeomCurves(prim)) {
                widths = curves.GetWidthsInterpolation();
            } else if (const UsdGeomPoints points = UsdGeomPoints(prim)) {
                widths = points.GetWidthsInterpolation();
            }
            if (!widths.IsEmpty()) {
                input.interpolations[UsdGeomTokens->widths] = widths;
            }
        }
        // Inherited constants too: a read may have spread one onto this prim's elements, and only
        // its composed value tells an unedited copy from an edit.
        for (const UsdGeomPrimvar& primvar : UsdGeomPrimvarsAPI(prim).FindPrimvarsWithInheritance()) {
            VtValue value;
            if (primvar.ComputeFlattened(&value, time)) {
                input.values[primvar.GetAttr().GetName()] = value;
                input.interpolations[primvar.GetAttr().GetName()] = primvar.GetInterpolation();
                if (primvar.GetAttr().GetPrim() != prim) {
                    input.inherited.insert(primvar.GetAttr().GetName());
                }
            }
            VtIntArray indices;
            if (primvar.IsIndexed() && primvar.GetIndices(&indices, time)) {
                input.values[TfToken(primvar.GetAttr().GetName().GetString() + ":indices")] = VtValue(indices);
            }
        }
        // An inherited primvar has no attribute on the prim, so it is never blocked here.
        for (const TfToken& name : blockable) {
            const UsdAttribute attribute = prim.GetAttribute(name);
            if (attribute && attribute.HasAuthoredValue()) {
                GeoUsdInputPrim::BlockableProperty& entry = input.blockable[name];
                entry.typeName = attribute.GetTypeName();
                entry.variability = attribute.GetVariability();
                entry.custom = attribute.IsCustom();
                entry.indexed = UsdGeomPrimvar::IsPrimvar(attribute) && UsdGeomPrimvar(attribute).IsIndexed();
            }
        }
        if (prim.IsA<UsdGeomGprim>()) {
            if (const UsdShadeMaterial bound = UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial()) {
                input.primMaterial = bound.GetPath();
            }
        }
        if (prim.IsA<UsdGeomMesh>()) {
            for (const UsdGeomSubset& subset : UsdShadeMaterialBindingAPI(prim).GetMaterialBindSubsets()) {
                const UsdShadeMaterial bound = UsdShadeMaterialBindingAPI(subset.GetPrim()).ComputeBoundMaterial();
                if (!bound) {
                    continue;
                }
                GeoUsdInputPrim::MaterialSubset entry;
                entry.name = subset.GetPrim().GetName();
                entry.material = bound.GetPath();
                VtIntArray members;
                subset.GetIndicesAttr().Get(&members, time);
                entry.indices.assign(members.begin(), members.end());
                input.materialSubsets.push_back(std::move(entry));
            }
        }
    }
    for (const SdfPath& path : materialTargets) {
        const UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim) {
            continue;
        }
        GeoUsdInputPrim& input = capture(prim);
        input.isMaterial = prim.IsA<UsdShadeMaterial>();
        if (!input.isMaterial) {
            const UsdShadeMaterial bound = UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial();
            if (bound) {
                input.boundMaterial = bound.GetPath();
            }
        }
    }

    for (const SdfPath& path : siblingParents) {
        const UsdPrim prim = stage->GetPrimAtPath(path);
        if (prim) {
            const TfTokenVector names = prim.GetAllChildrenNames();
            scene->children[path].insert(names.begin(), names.end());
        }
    }

    std::vector<const std::pair<const SdfPath, GeoUsdInputPrim>*> ordered;
    ordered.reserve(scene->prims.size());
    for (auto& entry : scene->prims) {
        GeoUsdInputPrim& input = entry.second;
        Hash64 h;
        h.append(U64(TfToken::HashFunctor()(input.typeName)));
        hashMatrix(h, input.world);
        hashMatrix(h, input.parentWorld);
        h.append(U64(input.resetsXformStack));
        h.append(U64(input.isMaterial));
        h.append(U64(SdfPath::Hash()(input.boundMaterial)));
        h.append(U64(SdfPath::Hash()(input.primMaterial)));
        h.append(U64(input.materialSubsets.size()));
        for (const GeoUsdInputPrim::MaterialSubset& subset : input.materialSubsets) {
            h.append(U64(TfToken::HashFunctor()(subset.name)));
            h.append(U64(SdfPath::Hash()(subset.material)));
            h.append(U64(subset.indices.size()));
            for (int i : subset.indices) {
                h.append(U64(std::int64_t(i)));
            }
        }
        std::vector<TfToken> names;
        for (const auto& value : input.values) {
            names.push_back(value.first);
        }
        std::sort(names.begin(), names.end());
        for (const TfToken& name : names) {
            h.append(U64(TfToken::HashFunctor()(name)));
            h.append(U64(input.values.at(name).GetHash()));
            const auto interpolation = input.interpolations.find(name);
            h.append(U64(interpolation == input.interpolations.end() ? 0 : TfToken::HashFunctor()(interpolation->second)));
            h.append(U64(input.inherited.count(name)));
        }
        std::vector<TfToken> authored(input.authored.begin(), input.authored.end());
        std::sort(authored.begin(), authored.end());
        h.append(U64(authored.size()));
        for (const TfToken& name : authored) {
            h.append(U64(TfToken::HashFunctor()(name)));
        }
        for (const auto& [name, target] : input.fields) {
            h.append(U64(TfToken::HashFunctor()(name)));
            h.append(U64(SdfPath::Hash()(target)));
        }
        std::vector<TfToken> blockableNames;
        for (const auto& entry : input.blockable) {
            blockableNames.push_back(entry.first);
        }
        std::sort(blockableNames.begin(), blockableNames.end());
        for (const TfToken& name : blockableNames) {
            const GeoUsdInputPrim::BlockableProperty& entry = input.blockable.at(name);
            h.append(U64(TfToken::HashFunctor()(name)));
            h.append(U64(entry.typeName.GetHash()));
            h.append(U64(entry.variability) | (U64(entry.custom) << 8) | (U64(entry.indexed) << 9));
        }
        h.computeHash();
        input.hash = h.value();
        ordered.push_back(&entry);
    }
    std::sort(ordered.begin(), ordered.end(), [](const auto* a, const auto* b) { return a->first < b->first; });
    Hash64 h;
    for (const auto* entry : ordered) {
        h.append(U64(SdfPath::Hash()(entry->first)));
        h.append(entry->second.hash);
    }
    std::vector<SdfPath> parents;
    parents.reserve(scene->children.size());
    for (const auto& entry : scene->children) {
        parents.push_back(entry.first);
    }
    std::sort(parents.begin(), parents.end());
    for (const SdfPath& parent : parents) {
        const auto& children = scene->children.at(parent);
        std::vector<TfToken> names(children.begin(), children.end());
        std::sort(names.begin(), names.end(), [](const TfToken& a, const TfToken& b) { return a.GetString() < b.GetString(); });
        h.append(U64(SdfPath::Hash()(parent)));
        h.append(U64(names.size()));
        for (const TfToken& name : names) {
            h.append(U64(TfToken::HashFunctor()(name)));
        }
    }
    h.computeHash();
    scene->hash = h.value();

    return scene;
}

NATRON_NAMESPACE_EXIT
