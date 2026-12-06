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
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>

#ifdef emit
#define NATRON_GEOUSDCONVERT_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4i.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/vt/dictionary.h>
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
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Hash64.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

typedef std::unordered_map<SdfPath, VtValue, SdfPath::Hash> GeoUsdValueMap;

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
    return GeoUsdType { storage, tupleSize, typeInfo, scalar, sizeof(Elem), &packArray<Elem>, &unpackArray<Elem>, exportable };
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
        return tk.xform;
    case eGeoUsdPrimOverride:
        break;
    case eGeoUsdPrimVolume:
        return tk.volume;
    }

    return TfToken();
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

bool
isWorldSpace(const GeoDetail& d)
{
    const GeoAttribute* a = d.findAttribute(eGeoAttribClassDetail, kGeoUsdWorldSpaceAttr);

    return a && (a->storage() == eGeoStorageInt32) && !a->isArray() && (a->get<std::int32_t>(0) != 0);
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

// The primitive attribute that places primitives, as GeoUsdConvert reads it: path, else name, when
// a single string. A name attribute never places VDB primitives: it names their grids.
const GeoAttribute*
primitivePathAttribute(const GeoDetail& d,
                       std::vector<std::string>* warnings)
{
    for (const char* name : { "path", "name" }) {
        const GeoAttribute* a = d.findAttribute(eGeoAttribClassPrimitive, name);
        if (!a) {
            continue;
        }
        if (a->storage() != eGeoStorageString || a->tupleSize() != 1 || a->isArray()) {
            if (warnings) {
                warnings->push_back(std::string("The primitive attribute ") + name + " is not a single string; it does not place primitives");
            }
            continue;
        }

        return a;
    }

    return nullptr;
}

// The file of one volume's grids, in primitive order, each stored under volumeStoredName().
bool
ensureVolumeFile(const GeoDetail& d,
                 const std::vector<std::size_t>& primitives,
                 const GeoAttribute* recorded,
                 const std::string& directory,
                 std::string* file,
                 std::string* error,
                 const GeoVDBAbortFunc& aborted)
{
    std::vector<GeoVDBStoredGrid> grids;
    grids.reserve(primitives.size());
    for (std::size_t off : primitives) {
        grids.push_back(GeoVDBStoredGrid { geoVDB(d, GeoOffset(off)).get(), volumeStoredName(d, recorded, GeoOffset(off)) });
    }

    return geoEnsureVDBFile(grids, directory, file, error, aborted);
}

const GeoAttribute*
usdSourceAttribute(const GeoDetail& d,
                   GeoAttribClassEnum cls)
{
    const GeoAttribute* a = d.findAttribute(cls, kGeoUsdSourceAttr);

    return (a && (a->storage() == eGeoStorageInt32) && (a->tupleSize() == 1) && !a->isArray()) ? a : nullptr;
}

bool
readFromUsd(const GeoAttribute* source,
            GeoOffset off)
{
    return source && (source->get<std::int32_t>(std::size_t(off)) != 0);
}

// The point attribute that places loose points, when it is a single string.
const GeoAttribute*
pointPathAttribute(const GeoDetail& d)
{
    const GeoAttribute* a = d.findAttribute(eGeoAttribClassPoint, "path");

    return (a && (a->storage() == eGeoStorageString) && (a->tupleSize() == 1) && !a->isArray()) ? a : nullptr;
}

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
// under @p root. Empty when the value names nothing.
SdfPath
resolvePathValue(std::string_view value,
                 const SdfPath& root)
{
    SdfPath path = (!value.empty() && value.front() == '/') ? SdfPath::AbsoluteRootPath() : root;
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
// into volumes as GeoUsdConvert groups them.
bool
ensureVolumeFilesOf(const GeoDetail& source,
                    const GeoUsdConvertOptions& options,
                    const GeoVDBAbortFunc& aborted,
                    std::string* directory,
                    std::set<const GeoDetail*>* visited)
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
    const GeoAttribute* pathAttr = primitivePathAttribute(d, nullptr);
    if (pathAttr && pathAttr->name() == kGeoNameAttr) {
        pathAttr = nullptr;
    }
    const GeoAttribute* recorded = recordedFieldAttribute(d);
    VolumeSplitter splitter;
    std::map<std::pair<SdfPath, std::size_t>, std::size_t> byVolume;
    std::vector<std::vector<std::size_t>> volumes;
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
        SdfPath path;
        if (pathAttr && pathAttr->get<std::int32_t>(std::size_t(off)) >= 0) {
            path = resolvePathValue(pathAttr->getString(std::size_t(off)), options.rootPath);
        }
        const std::size_t volume = splitter.place(path, volumeFieldToken(d, recorded, off));
        const auto it = byVolume.emplace(std::make_pair(path, volume), volumes.size()).first;
        if (it->second == volumes.size()) {
            volumes.emplace_back();
        }
        volumes[it->second].push_back(std::size_t(off));
    });
    if (!volumes.empty() && directory->empty()) {
        *directory = volumeDirectoryOf(options);
    }
    for (const std::vector<std::size_t>& volume : volumes) {
        if (aborted && aborted()) {
            return false;
        }
        std::string file;
        std::string error;
        if (!ensureVolumeFile(d, volume, recorded, *directory, &file, &error, aborted) && aborted && aborted()) {
            return false;
        }
    }
    for (const GeoDetailConstPtr& inside : contained) {
        if (!ensureVolumeFilesOf(*inside, options, aborted, directory, visited)) {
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

    return ensureVolumeFilesOf(detail, options, aborted, &directory, &visited);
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
};

struct GeoUsdConvert::SpecEntry {
    SdfSpecType type = SdfSpecTypeUnknown;
    std::int32_t partition = -1;
    // When set, the spec belongs to that prototype of the partition, which answers for it.
    std::int32_t prototype = -1;
    std::vector<std::pair<TfToken, VtValue>> fields;
    bool lazyDefault = false;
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
    // The file of all of a volume's grids, empty when unwritten.
    std::string volumeFile;
    // The input holds this prim, and with the type this partition authors.
    bool onInput = false;
    bool sameTypeOnInput = false;

    mutable std::mutex mutex;
    mutable std::shared_ptr<const GeoUsdValueMap> values;
    mutable bool hasSignature = false;
    mutable U64 signature = 0;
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

    const GeoAttribute* pathAttr = primitivePathAttribute(d, &_warnings);
    const GeoAttribute* recorded = recordedFieldAttribute(d);
    VolumeSplitter splitter;

    // Partitions keyed by (path, kind, volume) in first-use order; an empty path means unpathed.
    std::map<std::tuple<SdfPath, int, std::size_t>, std::size_t> byKey;
    std::vector<SdfPath> resolvedByString;
    std::vector<char> resolvedKnown;
    std::set<SdfPath> overridePaths;
    std::set<SdfPath> fromUsd;
    bool warnedBadUSDPath = false;
    const GeoAttribute* primitiveSource = usdSourceAttribute(d, eGeoAttribClassPrimitive);

    auto partitionFor = [&](const SdfPath& path, GeoUsdPrimKindEnum kind, std::size_t volume = 0) -> Partition& {
        const auto key = std::make_tuple(path, int(kind), volume);
        auto it = byKey.find(key);
        if (it == byKey.end()) {
            it = byKey.emplace(key, _partitions.size()).first;
            auto p = std::make_unique<Partition>();
            p->kind = kind;
            p->requestedPath = path;
            p->volume = volume;
            _partitions.push_back(std::move(p));
        }

        return *_partitions[it->second];
    };

    forEachLive(d.primitiveMap(), [&](GeoOffset off) {
        const GeoPrimitiveTypeEnum type = d.primitiveType(off);
        if (type == eGeoPrimitivePackedUSD) {
            const SdfPath source(std::string(geoPackedUSDPath(d, off)));
            if (source.IsEmpty() || !source.IsAbsolutePath() || !source.IsPrimPath()) {
                if (!warnedBadUSDPath) {
                    _warnings.push_back("A packed USD primitive has no valid source path; it is not exported");
                    warnedBadUSDPath = true;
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
            kind = _options.packedMode == eGeoUsdPackedNativeInstances ? eGeoUsdPrimNativeInstances : eGeoUsdPrimInstancer;
        } else if (type == eGeoPrimitiveVDB) {
            kind = eGeoUsdPrimVolume;
        }
        SdfPath path;
        if (pathAttr && (kind != eGeoUsdPrimVolume || pathAttr->name() != kGeoNameAttr)) {
            const std::int32_t s = pathAttr->get<std::int32_t>(std::size_t(off));
            if (s >= 0) {
                if (std::size_t(s) >= resolvedByString.size()) {
                    resolvedByString.resize(std::size_t(s) + 1);
                    resolvedKnown.resize(std::size_t(s) + 1, 0);
                }
                if (!resolvedKnown[std::size_t(s)]) {
                    resolvedByString[std::size_t(s)] = resolvePathValue(pathAttr->getString(std::size_t(off)), _options.rootPath);
                    resolvedKnown[std::size_t(s)] = 1;
                }
                path = resolvedByString[std::size_t(s)];
            }
        }
        if (!path.IsEmpty() && readFromUsd(primitiveSource, off)) {
            fromUsd.insert(path);
        }
        const std::size_t volume = kind == eGeoUsdPrimVolume ? splitter.place(path, volumeFieldToken(d, recorded, off)) : 0;
        partitionFor(path, kind, volume).primitives.push_back(std::size_t(off));
    });

    {
        std::vector<char> used(d.elementOffsetSize(eGeoAttribClassPoint), 0);
        forEachLive(d.vertexMap(), [&](GeoOffset v) {
            const GeoOffset p = d.vertexPoint(v);
            if (p >= 0 && std::size_t(p) < used.size()) {
                used[std::size_t(p)] = 1;
            }
        });
        const GeoAttribute* pointPath = pointPathAttribute(d);
        const GeoAttribute* pointSource = usdSourceAttribute(d, eGeoAttribClassPoint);
        std::vector<SdfPath> pointPathByString;
        std::vector<char> pointPathKnown;
        forEachLive(d.pointMap(), [&](GeoOffset p) {
            if (used[std::size_t(p)]) {
                return;
            }
            SdfPath path;
            if (pointPath) {
                const std::int32_t s = pointPath->get<std::int32_t>(std::size_t(p));
                if (s >= 0) {
                    if (std::size_t(s) >= pointPathByString.size()) {
                        pointPathByString.resize(std::size_t(s) + 1);
                        pointPathKnown.resize(std::size_t(s) + 1, 0);
                    }
                    if (!pointPathKnown[std::size_t(s)]) {
                        pointPathByString[std::size_t(s)] = resolvePathValue(pointPath->getString(std::size_t(p)), _options.rootPath);
                        pointPathKnown[std::size_t(s)] = 1;
                    }
                    path = pointPathByString[std::size_t(s)];
                }
            }
            if (!path.IsEmpty() && readFromUsd(pointSource, p)) {
                fromUsd.insert(path);
            }
            partitionFor(path, eGeoUsdPrimPoints).points.push_back(std::size_t(p));
        });
    }

    for (const auto& p : _partitions) {
        if ((p->kind == eGeoUsdPrimOverride) || p->requestedPath.IsEmpty()) {
            continue;
        }
        GeoUsdPlacementEnum placement = eGeoUsdPlacedAsRequested;
        const SdfPath placed = geoUsdPlacedPath(p->requestedPath, _options.rootPath, _options.inputScene.get(), fromUsd.count(p->requestedPath) != 0, &placement);
        if (placement == eGeoUsdPlacedSourceGone) {
            _warnings.push_back(p->requestedPath.GetString() + " is not in the input scene; it goes under " + _options.rootPath.GetString());
        } else if (placement == eGeoUsdPlacedCollision) {
            _warnings.push_back(p->requestedPath.GetString() + " is already in the input scene and the geometry was not read from it; it goes under " + _options.rootPath.GetString());
        }
        p->requestedPath = placed;
    }

    std::vector<const Partition*> sheared;
    for (const auto& p : _partitions) {
        if (p->kind != eGeoUsdPrimInstancer) {
            continue;
        }
        // A generated child path is never on the input, so it shares the frame of its base.
        const GfMatrix4d frame = frameOf(p->requestedPath.IsEmpty() ? _options.rootPath : p->requestedPath);
        for (std::size_t off : p->primitives) {
            if (shears(relativeTo(geoUsdMatrix(geoPackedTransform(d, GeoOffset(off))), frame))) {
                p->kind = eGeoUsdPrimNativeInstances;
                sheared.push_back(p.get());
                break;
            }
        }
    }

    // Final prim paths: unpathed partitions get <root>/<kind>_0, a path shared by several kinds
    // (or by a packed USD override) gets one <kind>_0 child per kind, and a path holding several
    // volumes one volume_0 child per volume.
    std::map<SdfPath, std::set<int>> kindsPerPath;
    std::map<SdfPath, std::size_t> volumesPerPath;
    for (const auto& p : _partitions) {
        if (!p->requestedPath.IsEmpty()) {
            kindsPerPath[p->requestedPath].insert(int(p->kind));
        }
        if (p->kind == eGeoUsdPrimVolume) {
            volumesPerPath[p->requestedPath] += 1;
        }
    }
    std::set<SdfPath> taken;
    for (const auto& p : _partitions) {
        if (p->kind == eGeoUsdPrimOverride) {
            taken.insert(p->requestedPath);
        }
    }
    for (const auto& p : _partitions) {
        if (p->kind == eGeoUsdPrimOverride) {
            p->path = p->requestedPath;
            p->onInput = inputPrim(p->path) != nullptr;
            continue;
        }
        if ((p->kind == eGeoUsdPrimVolume) && (p->volume == 0) && (volumesPerPath[p->requestedPath] > 1)) {
            const SdfPath& at = p->requestedPath.IsEmpty() ? _options.rootPath : p->requestedPath;
            _volumeNotes.push_back("The grids at " + at.GetString() + " repeat field names, so they make " + std::to_string(volumesPerPath[p->requestedPath]) + " volumes");
        }
        SdfPath base;
        if (p->requestedPath.IsEmpty()) {
            base = _options.rootPath;
        } else if (kindsPerPath[p->requestedPath].size() > 1) {
            base = p->requestedPath;
            if ((p->kind != eGeoUsdPrimVolume) || (p->volume == 0)) {
                _warnings.push_back("Primitives of different types share the path " + p->requestedPath.GetString() + "; each type becomes a child prim of it");
            }
        } else if ((p->kind == eGeoUsdPrimVolume) && (volumesPerPath[p->requestedPath] > 1)) {
            base = p->requestedPath;
        } else {
            p->path = p->requestedPath;
            taken.insert(p->path);
            continue;
        }
        for (int i = 0;; ++i) {
            const SdfPath candidate = base.AppendChild(TfToken(kindName(p->kind) + "_" + std::to_string(i)));
            if (taken.insert(candidate).second) {
                p->path = candidate;
                break;
            }
        }
    }
    for (const Partition* p : sheared) {
        _shearedInstances.push_back(p->path);
        _warnings.push_back("Packed geometry at " + p->path.GetString() + " is sheared, which a point instancer cannot hold; it is written as native instances");
    }
    for (const auto& p : _partitions) {
        if (p->kind == eGeoUsdPrimOverride) {
            continue;
        }
        const GeoUsdInputPrim* input = inputPrim(p->path);
        p->onInput = input != nullptr;
        p->sameTypeOnInput = input && input->typeName == kindTypeName(p->kind);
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
        bool underRoot = false;
        for (const auto& p : _partitions) {
            underRoot = underRoot || p->path.HasPrefix(_options.rootPath);
        }
        if (underRoot) {
            ensurePrim(_options.rootPath, SdfSpecifierDef, TfToken());
        }
    }

    for (std::size_t i = 0; i < _partitions.size(); ++i) {
        Partition& p = *_partitions[i];
        if (p.kind == eGeoUsdPrimInstancer || p.kind == eGeoUsdPrimNativeInstances) {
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
                GeoUsdConvertOptions sub = _options;
                sub.inputScene.reset();
                sub.prototypeViewportLod.clear();
                if (lod) {
                    const auto first = std::find(p.instancePrototype.begin(), p.instancePrototype.end(), std::int32_t(k));
                    sub.prototypeViewportLod = std::string(lod->getString(p.primitives[std::size_t(first - p.instancePrototype.begin())]));
                }
                sub.rootPath = p.path.AppendChild(tk.prototypes).AppendChild(TfToken("proto_" + std::to_string(k)));
                p.prototypes.push_back(std::shared_ptr<const GeoUsdConvert>(new GeoUsdConvert(p.prototypeDetails[k], sub, true)));
                const GeoUsdConvert& proto = *p.prototypes.back();
                _volumeNotes.insert(_volumeNotes.end(), proto._volumeNotes.begin(), proto._volumeNotes.end());
                _volumeWriteFailures.insert(_volumeWriteFailures.end(), proto._volumeWriteFailures.begin(), proto._volumeWriteFailures.end());
            }
        }
        planProperties(p);
        trimInputOverrides(p);
        addPartitionSpecs(i);
    }
    finishSpecs();
}

GeoUsdConvert::SpecEntry&
GeoUsdConvert::ensurePrim(const SdfPath& path,
                          SdfSpecifier specifier,
                          const TfToken& typeName)
{
    const Tokens& tk = tokens();
    // A def would retype a prim the input already holds, so the input's own prims stay overs.
    if (specifier == SdfSpecifierDef && path != _topPath && inputPrim(path)) {
        specifier = SdfSpecifierOver;
    }
    auto it = _specs.find(path);
    if (it != _specs.end()) {
        SpecEntry& e = it->second;
        if (e.type == SdfSpecTypePrim) {
            const VtValue* current = e.get(SdfFieldKeys->Specifier);
            if (specifier == SdfSpecifierDef && current && current->Get<SdfSpecifier>() == SdfSpecifierOver) {
                e.set(SdfFieldKeys->Specifier, VtValue(SdfSpecifierDef));
                if (!e.get(SdfFieldKeys->TypeName) && path.HasPrefix(_options.rootPath)) {
                    e.set(SdfFieldKeys->TypeName, VtValue(tk.xform));
                }
                if (path != _topPath) {
                    ensurePrim(path.GetParentPath(), SdfSpecifierDef, TfToken());
                }
            }
            if (!typeName.IsEmpty()) {
                e.set(SdfFieldKeys->TypeName, VtValue(typeName));
            }
        }

        return e;
    }
    const SdfPath parent = path.GetParentPath();
    SpecEntry& parentEntry = ensurePrim(parent, specifier == SdfSpecifierOver ? SdfSpecifierOver : SdfSpecifierDef, TfToken());
    parentEntry.primChildren.push_back(path.GetNameToken());

    SpecEntry e;
    e.type = SdfSpecTypePrim;
    e.set(SdfFieldKeys->Specifier, VtValue(specifier));
    if (!typeName.IsEmpty()) {
        e.set(SdfFieldKeys->TypeName, VtValue(typeName));
    } else if (specifier == SdfSpecifierDef && path.HasPrefix(_options.rootPath)) {
        e.set(SdfFieldKeys->TypeName, VtValue(tk.xform));
    }

    return _specs.emplace(path, std::move(e)).first->second;
}

GeoUsdConvert::SpecEntry&
GeoUsdConvert::addProperty(const SdfPath& primPath,
                           const PropertyPlan& plan)
{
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
        e.set(SdfFieldKeys->Custom, VtValue(false));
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

    std::vector<std::pair<GeoAttribClassEnum, TfToken>> classes;
    switch (p.kind) {
    case eGeoUsdPrimMesh:
        builtin(UsdGeomTokens->points, n->Point3fArray);
        builtin(UsdGeomTokens->faceVertexCounts, n->IntArray);
        builtin(UsdGeomTokens->faceVertexIndices, n->IntArray);
        builtin(UsdGeomTokens->extent, n->Float3Array);
        uniformToken(UsdGeomTokens->subdivisionScheme, UsdGeomTokens->none);
        classes = { { eGeoAttribClassDetail, UsdGeomTokens->constant },
                    { eGeoAttribClassPrimitive, UsdGeomTokens->uniform },
                    { eGeoAttribClassPoint, UsdGeomTokens->vertex },
                    { eGeoAttribClassVertex, UsdGeomTokens->faceVarying } };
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
        classes = { { eGeoAttribClassDetail, UsdGeomTokens->constant },
                    { eGeoAttribClassPrimitive, UsdGeomTokens->uniform },
                    { eGeoAttribClassPoint, UsdGeomTokens->vertex },
                    { eGeoAttribClassVertex, UsdGeomTokens->vertex } };
        break;
    case eGeoUsdPrimPoints:
        builtin(UsdGeomTokens->points, n->Point3fArray);
        builtin(UsdGeomTokens->extent, n->Float3Array);
        classes = { { eGeoAttribClassDetail, UsdGeomTokens->constant },
                    { eGeoAttribClassPoint, UsdGeomTokens->vertex } };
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
        builtin(tokens().xformOpTransform, n->Matrix4d);
        PropertyPlan order;
        order.name = UsdGeomTokens->xformOpOrder;
        order.typeName = n->TokenArray;
        order.variability = SdfVariabilityUniform;
        order.source = eGeoUsdSourceStatic;
        // The over replaces the input's op order, which would otherwise lose its reset.
        const GeoUsdInputPrim* input = inputPrim(p.path);
        if (input && input->resetsXformStack) {
            order.staticDefault = VtValue(VtTokenArray { UsdGeomXformOpTypes->resetXformStack, tokens().xformOpTransform });
        } else {
            order.staticDefault = VtValue(VtTokenArray { tokens().xformOpTransform });
        }
        p.properties.push_back(std::move(order));

        return;
    }
    case eGeoUsdPrimVolume: {
        builtin(UsdGeomTokens->extent, n->Float3Array);
        const GeoUsdInputPrim* input = inputPrim(p.path);
        // As a mesh's points are: in world space the prim's transform cancels its parents', and
        // otherwise an over keeps the input's transform.
        if (isWorldSpace(d) || !p.onInput) {
            builtin(tokens().xformOpTransform, n->Matrix4d);
            PropertyPlan order;
            order.name = UsdGeomTokens->xformOpOrder;
            order.typeName = n->TokenArray;
            order.variability = SdfVariabilityUniform;
            order.source = eGeoUsdSourceStatic;
            if (input && input->resetsXformStack) {
                order.staticDefault = VtValue(VtTokenArray { UsdGeomXformOpTypes->resetXformStack, tokens().xformOpTransform });
            } else {
                order.staticDefault = VtValue(VtTokenArray { tokens().xformOpTransform });
            }
            p.properties.push_back(std::move(order));
        }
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
        std::string error;
        if (!ensureVolumeFile(d, p.primitives, recorded, directory, &p.volumeFile, &error, _options.aborted)) {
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

    const bool widthsAllowed = isCurveKind(p.kind) || p.kind == eGeoUsdPrimPoints;
    for (const auto& [cls, interpolation] : classes) {
        for (std::size_t i = 0; i < d.attributeCount(cls); ++i) {
            const GeoAttribute& a = d.attribute(cls, i);
            const std::string& name = a.name();
            if (cls == eGeoAttribClassPoint && name == GeoDetail::kPositionName) {
                continue;
            }
            if (cls == eGeoAttribClassPrimitive && (name == "path" || name == "name" || isPackedIntrinsic(name) || (isBezierKind(p.kind) && (name == kGeoBezierOrderAttr || name == kGeoBezierClosedAttr)))) {
                continue;
            }
            if ((cls == eGeoAttribClassPoint && name == "path") || (cls == eGeoAttribClassDetail && name == kGeoUsdWorldSpaceAttr) || ((cls == eGeoAttribClassPoint || cls == eGeoAttribClassPrimitive) && name == kGeoUsdSourceAttr) || (cls == eGeoAttribClassPrimitive && name == kGeoUsdFieldAttr)) {
                continue;
            }
            if (a.isArray()) {
                _warnings.push_back("The array attribute " + name + " is not exported");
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
            const bool f32 = a.storage() == eGeoStorageFloat32;
            if (name == "N" && f32 && a.tupleSize() == 3) {
                plan.name = UsdGeomTokens->normals;
                plan.typeName = n->Normal3fArray;
                plan.type = findExportType(eGeoStorageFloat32, 3, eGeoTypeInfoNormal);
            } else if (name == "v" && cls == eGeoAttribClassPoint && (f32 || a.storage() == eGeoStorageFloat64) && a.tupleSize() == 3) {
                // Point-based velocities, which motion blur reads, carry no interpolation.
                plan.name = UsdGeomTokens->velocities;
                plan.typeName = n->Vector3fArray;
                plan.type = findExportType(eGeoStorageFloat32, 3, eGeoTypeInfoVector);
                plan.interpolation = TfToken();
                plan.toFloat32 = !f32;
            } else if (name == "uv" && f32 && (a.tupleSize() == 2 || a.tupleSize() == 3)) {
                plan.name = TfToken("primvars:st");
                plan.typeName = n->TexCoord2fArray;
                plan.type = findExportType(eGeoStorageFloat32, 2, eGeoTypeInfoTextureCoord);
                plan.toTexCoord2 = a.tupleSize() == 3;
            } else if (name == "Cd" && f32 && a.tupleSize() == 3) {
                plan.name = TfToken("primvars:displayColor");
                plan.typeName = n->Color3fArray;
                plan.type = findExportType(eGeoStorageFloat32, 3, eGeoTypeInfoColour);
            } else if (name == "pscale" && (f32 || a.storage() == eGeoStorageFloat64) && a.tupleSize() == 1 && widthsAllowed) {
                plan.name = UsdGeomTokens->widths;
                plan.typeName = n->FloatArray;
                plan.type = findExportType(eGeoStorageFloat32, 1, eGeoTypeInfoNone);
                plan.radiusToWidth = true;
            } else {
                plan.name = TfToken("primvars:" + TfMakeValidIdentifier(name));
                if (a.storage() == eGeoStorageDict) {
                    plan.typeName = n->StringArray;
                    plan.dictJson = true;
                } else if (a.storage() == eGeoStorageString) {
                    if (a.tupleSize() != 1) {
                        _warnings.push_back("The string attribute " + name + " has several components and is not exported");
                        continue;
                    }
                    plan.typeName = n->StringArray;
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
            }
            if (!used.insert(plan.name).second) {
                _warnings.push_back("The attribute " + name + " maps to " + plan.name.GetString() + ", which another attribute already fills; it is not exported");
                continue;
            }
            p.properties.push_back(std::move(plan));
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

    if (p.kind == eGeoUsdPrimPoints && !used.count(UsdGeomTokens->widths)) {
        // USD's fallback width of 1.0 would draw each point a unit wide.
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

void
GeoUsdConvert::trimInputOverrides(Partition& p)
{
    if (!p.sameTypeOnInput || (p.kind != eGeoUsdPrimMesh && !isCurveKind(p.kind) && p.kind != eGeoUsdPrimPoints)) {
        return;
    }
    const GeoUsdInputPrim& input = *inputPrim(p.path);
    auto values = std::make_shared<GeoUsdValueMap>();
    buildValues(p, *values);

    const auto inputValue = [&](const TfToken& name) -> const VtValue* {
        const auto it = input.values.find(name);

        return it == input.values.end() ? nullptr : &it->second;
    };
    const auto unchanged = [&](const TfToken& name) {
        const auto it = values->find(p.path.AppendProperty(name));
        const VtValue* before = inputValue(name);

        return it != values->end() && before && *before == it->second;
    };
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

    std::vector<PropertyPlan> kept;
    std::vector<PropertyPlan> blocks;
    for (PropertyPlan& plan : p.properties) {
        bool keep;
        if (plan.name == UsdGeomTokens->points) {
            keep = true;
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
        if (!plan.relationship && inputValue(indices)) {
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
GeoUsdConvert::overrideParent(const Partition& p) const
{
    if (const GeoUsdInputPrim* input = inputPrim(p.path)) {
        return input->parentWorld;
    }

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
    case eGeoUsdPrimOverride:
        specifier = SdfSpecifierOver;
        break;
    case eGeoUsdPrimVolume:
        typeName = tk.volume;
        break;
    }
    if (p.onInput) {
        specifier = SdfSpecifierOver;
        if (p.sameTypeOnInput) {
            typeName = TfToken();
        }
    }
    SpecEntry& primEntry = ensurePrim(p.path, specifier, typeName);
    primEntry.partition = pi;
    if (!p.customData.empty()) {
        primEntry.set(SdfFieldKeys->CustomData, VtValue(p.customData));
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

    if (p.prototypes.empty()) {
        return;
    }
    const SdfPath container = p.path.AppendChild(tk.prototypes);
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
    const GeoAttribute* lod = viewportLodAttribute(*_detail);
    for (std::size_t i = 0; i < p.primitives.size(); ++i) {
        const SdfPath instancePath = p.path.AppendChild(TfToken("instance_" + std::to_string(i)));
        SpecEntry& instance = ensurePrim(instancePath, SdfSpecifierDef, tk.xform);
        instance.partition = pi;
        instance.set(SdfFieldKeys->Instanceable, VtValue(true));
        SdfReferenceListOp refs;
        refs.SetPrependedItems({ SdfReference(std::string(), p.prototypes[std::size_t(p.instancePrototype[i])]->_topPath) });
        instance.set(SdfFieldKeys->References, VtValue(refs));
        PropertyPlan xform;
        xform.name = tk.xformOpTransform;
        xform.typeName = SdfValueTypeNames->Matrix4d;
        addProperty(instancePath, xform).partition = pi;
        PropertyPlan order;
        order.name = UsdGeomTokens->xformOpOrder;
        order.typeName = SdfValueTypeNames->TokenArray;
        order.variability = SdfVariabilityUniform;
        order.source = eGeoUsdSourceStatic;
        order.staticDefault = VtValue(VtTokenArray { tk.xformOpTransform });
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

GeoUsdPrimKindEnum
GeoUsdConvert::partitionKind(std::size_t partition) const
{
    return _partitions.at(partition)->kind;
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

U64
GeoUsdConvert::computeSignature(const Partition& p) const
{
    const GeoDetail& d = *_detail;
    Hash64 h;
    h.append(U64(p.kind));
    h.append(U64(SdfPath::Hash()(p.path)));
    h.append(U64(p.primitives.size()));
    h.append(U64(p.points.size()));

    std::vector<std::size_t> vertices;
    std::vector<std::size_t> pointOffsets = p.points;
    for (std::size_t off : p.primitives) {
        h.append(U64(off));
        const GeoVertexRange r = d.primitiveVertices(GeoOffset(off));
        for (GeoOffset v = r.start; v < r.start + r.count; ++v) {
            vertices.push_back(std::size_t(v));
            pointOffsets.push_back(std::size_t(d.vertexPoint(v)));
        }
    }
    for (std::size_t off : p.points) {
        h.append(U64(off));
    }
    const std::vector<std::size_t> primPages = pagesOf(p.primitives);
    const std::vector<std::size_t> vertexPages = pagesOf(vertices);
    const std::vector<std::size_t> pointPages = pagesOf(pointOffsets);

    const GeoTopology& topo = d.topology();
    hashPages(h, topo.primitiveTypeColumn(), primPages);
    hashPages(h, topo.primitiveVertexStartColumn(), primPages);
    hashPages(h, topo.primitiveVertexCountColumn(), primPages);
    hashPages(h, topo.vertexPointColumn(), vertexPages);
    const std::pair<GeoAttribClassEnum, const std::vector<std::size_t>*> classes[] = {
        { eGeoAttribClassPoint, &pointPages },
        { eGeoAttribClassVertex, &vertexPages },
        { eGeoAttribClassPrimitive, &primPages },
    };
    for (const auto& [cls, pages] : classes) {
        for (std::size_t i = 0; i < d.attributeCount(cls); ++i) {
            const GeoAttribute& a = d.attribute(cls, i);
            h.append(U64(std::hash<std::string>()(a.name())));
            h.append(U64(a.storage()));
            h.append(U64(a.tupleSize()));
            h.append(U64(a.typeInfo()));
            h.append(U64(a.isArray()));
            hashPages(h, a, *pages);
        }
        if (cls != eGeoAttribClassVertex) {
            for (const std::string& g : d.groupNames(cls)) {
                h.append(U64(std::hash<std::string>()(g)));
                h.append(d.findGroup(cls, g)->contentHash());
            }
        }
    }
    for (std::size_t i = 0; i < d.attributeCount(eGeoAttribClassDetail); ++i) {
        const GeoAttribute& a = d.attribute(eGeoAttribClassDetail, i);
        h.append(U64(std::hash<std::string>()(a.name())));
        h.append(a.contentHash());
    }
    for (const std::string& g : d.groupNames(eGeoAttribClassVertex)) {
        h.append(U64(std::hash<std::string>()(g)));
    }
    for (const GeoDetailConstPtr& proto : p.prototypeDetails) {
        h.append(proto ? proto->contentHash() : U64(0));
    }
    if (p.kind == eGeoUsdPrimVolume) {
        // The grid references are indices, unchanged when the grid behind one is replaced.
        for (std::size_t off : p.primitives) {
            h.append(geoVDB(d, GeoOffset(off))->contentHash());
        }
        h.append(U64(std::hash<std::string>()(p.volumeFile)));
    }
    if (const GeoUsdInputPrim* input = inputPrim(p.path)) {
        h.append(input->hash);
    }
    if (p.kind == eGeoUsdPrimOverride) {
        hashMatrix(h, overrideParent(p));
    } else {
        hashMatrix(h, frameOf(p.path));
    }
    h.computeHash();

    return h.value();
}

std::size_t
GeoUsdConvert::adoptUnchangedPartitions(const GeoUsdConvert& previous)
{
    std::map<SdfPath, std::size_t> before;
    for (std::size_t i = 0; i < previous._partitions.size(); ++i) {
        before.emplace(previous._partitions[i]->path, i);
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
        if (!values || previous.partitionSignature(it->second) != partitionSignature(i)) {
            continue;
        }
        std::lock_guard<std::mutex> lock(p.mutex);
        p.values = values;
        p.prototypes = old.prototypes;
        ++adopted;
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
    }

    return p.values;
}

void
GeoUsdConvert::buildValues(const Partition& p,
                           GeoUsdValueMap& values) const
{
    const Tokens& tk = tokens();
    const GeoDetail& d = *_detail;

    if (p.kind == eGeoUsdPrimVolume) {
        const GeoUsdInputPrim* input = inputPrim(p.path);
        if (isWorldSpace(d)) {
            const GfMatrix4d parent = input ? input->parentWorld : frameOf(p.path);
            values[p.path.AppendProperty(tk.xformOpTransform)] = VtValue(relativeTo(GfMatrix4d(1.), parent));
        } else if (!p.onInput) {
            values[p.path.AppendProperty(tk.xformOpTransform)] = VtValue(GfMatrix4d(1.));
        }
        GfRange3d range;
        for (std::size_t off : p.primitives) {
            const GeoBounds b = geoVDBBounds(d, GeoOffset(off));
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

    if (p.kind == eGeoUsdPrimOverride || p.kind == eGeoUsdPrimNativeInstances || p.kind == eGeoUsdPrimInstancer) {
        if (p.kind == eGeoUsdPrimOverride) {
            const GfMatrix4d world = geoUsdMatrix(geoPackedTransform(d, GeoOffset(p.primitives.front())));
            values[p.path.AppendProperty(tk.xformOpTransform)] = VtValue(relativeTo(world, overrideParent(p)));

            return;
        }
        const GfMatrix4d frame = frameOf(p.path);
        if (p.kind == eGeoUsdPrimNativeInstances) {
            for (std::size_t i = 0; i < p.primitives.size(); ++i) {
                const SdfPath instancePath = p.path.AppendChild(TfToken("instance_" + std::to_string(i)));
                const GfMatrix4d world = geoUsdMatrix(geoPackedTransform(d, GeoOffset(p.primitives[i])));
                values[instancePath.AppendProperty(tk.xformOpTransform)] = VtValue(relativeTo(world, frame));
            }

            return;
        }
        const std::size_t n = p.primitives.size();
        VtIntArray protoIndices(n);
        VtVec3fArray positions(n);
        VtQuathArray orientations(n);
        VtVec3fArray scales(n);
        for (std::size_t i = 0; i < n; ++i) {
            const GfMatrix4d m = relativeTo(geoUsdMatrix(geoPackedTransform(d, GeoOffset(p.primitives[i]))), frame);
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
    VtIntArray counts;
    for (std::size_t off : p.primitives) {
        const GeoVertexRange r = d.primitiveVertices(GeoOffset(off));
        counts.push_back(int(r.count));
        for (GeoOffset v = r.start; v < r.start + r.count; ++v) {
            vertices.push_back(std::size_t(v));
        }
    }

    // The offset behind each USD point.
    std::vector<std::size_t> pointElems;
    if (p.kind == eGeoUsdPrimPoints) {
        pointElems = p.points;
    } else if (isCurveKind(p.kind)) {
        pointElems.reserve(vertices.size());
        for (std::size_t v : vertices) {
            pointElems.push_back(std::size_t(d.vertexPoint(GeoOffset(v))));
        }
    } else {
        pointElems.reserve(vertices.size());
        for (std::size_t v : vertices) {
            pointElems.push_back(std::size_t(d.vertexPoint(GeoOffset(v))));
        }
        std::sort(pointElems.begin(), pointElems.end());
        pointElems.erase(std::unique(pointElems.begin(), pointElems.end()), pointElems.end());
        VtIntArray indices(vertices.size());
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            const std::size_t pt = std::size_t(d.vertexPoint(GeoOffset(vertices[i])));
            indices[i] = int(std::lower_bound(pointElems.begin(), pointElems.end(), pt) - pointElems.begin());
        }
        values[p.path.AppendProperty(UsdGeomTokens->faceVertexIndices)] = VtValue(indices);
    }

    VtVec3fArray points = gatherPositions(d, pointElems);
    const bool worldSpace = isWorldSpace(d);
    const GfMatrix4d toPrim = worldSpace ? relativeTo(GfMatrix4d(1.), frameOf(p.path)) : GfMatrix4d(1.);
    if (worldSpace) {
        for (GfVec3f& point : points) {
            point = GfVec3f(toPrim.Transform(GfVec3d(point)));
        }
    }
    values[p.path.AppendProperty(UsdGeomTokens->points)] = VtValue(points);
    values[p.path.AppendProperty(UsdGeomTokens->extent)] = VtValue(extentOf(points));
    if (p.kind == eGeoUsdPrimMesh) {
        values[p.path.AppendProperty(UsdGeomTokens->faceVertexCounts)] = VtValue(counts);
    } else if (isCurveKind(p.kind)) {
        values[p.path.AppendProperty(UsdGeomTokens->curveVertexCounts)] = VtValue(counts);
    }

    const std::vector<std::size_t> detailElems { 0 };
    auto elementsOf = [&](GeoAttribClassEnum cls, const TfToken& interpolation) -> const std::vector<std::size_t>& {
        switch (cls) {
        case eGeoAttribClassPoint:
            return pointElems;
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

    for (const PropertyPlan& plan : p.properties) {
        const SdfPath path = p.path.AppendProperty(plan.name);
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
        if (plan.source != eGeoUsdSourceAttribute) {
            continue;
        }
        const GeoAttribute* a = d.findAttribute(plan.cls, plan.attribute);
        if (!a) {
            continue;
        }
        const std::vector<std::size_t>& elems = elementsOf(plan.cls, plan.interpolation);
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
            VtStringArray strings(elems.size());
            for (std::size_t i = 0; i < elems.size(); ++i) {
                strings[i] = std::string(a->getString(elems[i]));
            }
            values[path] = VtValue(strings);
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
        if (plan.toFloat32) {
            if (worldSpace && tuple == 3 && isDirection(plan.type->typeInfo)) {
                carryDirections(flat.data(), a->storage(), elems.size(), directionMatrix(toPrim, plan.type->typeInfo), plan.type->typeInfo);
            }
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
        if (worldSpace && !plan.toTexCoord2 && (plan.elementSize <= 1) && (tuple == 3) && isDirection(plan.type->typeInfo)) {
            carryDirections(flat.data(), a->storage(), elems.size(), directionMatrix(toPrim, plan.type->typeInfo), plan.type->typeInfo);
        }
        const std::size_t scalars = elems.size() * (plan.toTexCoord2 ? 2 : tuple);
        const std::size_t count = scalars * storageBytes(a->storage()) / plan.type->elementBytes;
        values[path] = plan.type->pack(flat.data(), count);
    }

    if (!points.empty() && ((p.kind == eGeoUsdPrimPoints) || isCurveKind(p.kind))) {
        // Points and curves draw half their width beyond their positions.
        float widest = 0.f;
        for (const PropertyPlan& plan : p.properties) {
            if (plan.name != UsdGeomTokens->widths) {
                continue;
            }
            const VtValue* widths = &plan.staticDefault;
            if (plan.source == eGeoUsdSourceAttribute) {
                const auto authored = values.find(p.path.AppendProperty(plan.name));
                widths = (authored != values.end()) ? &authored->second : nullptr;
            }
            if (widths && widths->IsHolding<VtFloatArray>()) {
                for (const float width : widths->UncheckedGet<VtFloatArray>()) {
                    widest = std::max(widest, width);
                }
            }
        }
        if (widest > 0.f) {
            VtVec3fArray extent = extentOf(points);
            const GfVec3f pad(0.5f * widest);
            extent[0] -= pad;
            extent[1] += pad;
            values[p.path.AppendProperty(UsdGeomTokens->extent)] = VtValue(extent);
        }
    }

    for (const auto& [name, groupName] : p.subsets) {
        const GeoElementGroup* group = d.findGroup(eGeoAttribClassPrimitive, groupName);
        VtIntArray indices;
        for (std::size_t i = 0; i < p.primitives.size(); ++i) {
            if (group && group->contains(GeoOffset(p.primitives[i]))) {
                indices.push_back(int(i));
            }
        }
        values[p.path.AppendChild(name).AppendProperty(UsdGeomTokens->indices)] = VtValue(indices);
    }
}

int
GeoUsdConvert::specPartition(const SdfPath& path) const
{
    const SpecEntry* e = findEntry(path);

    return e ? int(e->partition) : -1;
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
        return true;
    }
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
            layer->SetTimeSample(path, time.GetValue(), value);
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
            if (type != eGeoPrimitivePolygon && type != eGeoPrimitivePolyline) {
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
            const GeoOffset created = b.appendPrimitive(type, corners);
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

// Writes @p value, one element per offset (only the first for the detail class), into the
// attribute @p name. uv widens texture coordinates to three components.
void
readValue(ReadTarget& t,
          GeoAttribClassEnum cls,
          const std::string& name,
          const SdfValueTypeName& typeName,
          int elementSize,
          const VtValue& value,
          const std::vector<std::size_t>& offsets)
{
    const SdfValueTypeName scalar = typeName.GetScalarType();
    const std::size_t expected = offsets.size();

    if (scalar == SdfValueTypeNames->Bool) {
        VtBoolArray flags;
        if (value.IsHolding<VtBoolArray>()) {
            flags = value.UncheckedGet<VtBoolArray>();
        } else if (value.IsHolding<bool>()) {
            flags = VtBoolArray(1, value.UncheckedGet<bool>());
        }
        if (cls == eGeoAttribClassDetail || flags.size() != expected) {
            t.warn("the bool primvar " + name + " does not match its interpolation and is skipped");

            return;
        }
        GeoElementGroup& group = t.builder.addGroup(cls, name);
        for (std::size_t i = 0; i < expected; ++i) {
            if (flags[i]) {
                group.add(GeoOffset(offsets[i]));
            }
        }

        return;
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
        if (strings.size() < expected || (cls != eGeoAttribClassDetail && strings.size() != expected)) {
            t.warn("the primvar " + name + " does not match its interpolation and is skipped");

            return;
        }
        GeoAttributeDesc desc;
        desc.name = name;
        desc.storage = eGeoStorageString;
        GeoAttribute* a = writableAttribute(t, cls, desc);
        if (!a) {
            return;
        }
        for (std::size_t i = 0; i < expected; ++i) {
            a->setString(offsets[i], strings[i]);
        }

        return;
    }

    const GeoUsdType* type = findReadType(scalar);
    if (!type) {
        t.warn("the primvar " + name + " has the unsupported type " + scalar.GetAsToken().GetString() + " and is skipped");

        return;
    }
    std::vector<std::uint64_t> flat;
    std::size_t count = 0;
    if (!type->unpack(value, &flat, &count)) {
        t.warn("the primvar " + name + " holds an unexpected value and is skipped");

        return;
    }
    const bool texCoord = name == "uv" && type->storage == eGeoStorageFloat32 && type->tupleSize == 2 && elementSize <= 1;
    int tuple = type->tupleSize * std::max(1, elementSize);
    if (tuple > GeoAttribute::kMaxTupleSize || (elementSize > 1 && type->tupleSize == 16)) {
        t.warn("the primvar " + name + " has too many components and is skipped");

        return;
    }
    const std::size_t elements = count / std::size_t(std::max(1, elementSize));
    if (elements < expected || (cls != eGeoAttribClassDetail && elements != expected)) {
        t.warn("the primvar " + name + " does not match its interpolation and is skipped");

        return;
    }
    if (type->typeInfo == eGeoTypeInfoMatrix) {
        double* m = reinterpret_cast<double*>(flat.data());
        for (std::size_t i = 0; i < count; ++i) {
            transpose16(m + i * 16);
        }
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
    desc.typeInfo = elementSize > 1 ? eGeoTypeInfoNone : (texCoord ? eGeoTypeInfoTextureCoord : type->typeInfo);
    GeoAttribute* a = writableAttribute(t, cls, desc);
    if (!a) {
        return;
    }
    scatterComponents(*a, offsets, flat);
}

bool
isDictPrimvar(const UsdGeomPrimvar& pv)
{
    const VtValue tag = pv.GetAttr().GetCustomDataByKey(TfToken(kDictPrimvarTag));

    return tag.IsHolding<bool>() && tag.UncheckedGet<bool>();
}

void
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
        return;
    }
    for (std::size_t i = 0; i < offsets.size(); ++i) {
        a->setDict(offsets[i], dicts[i]);
    }
}

void
readDictPrimvar(ReadTarget& t,
                GeoAttribClassEnum cls,
                const std::string& name,
                const VtValue& value,
                const std::vector<std::size_t>& offsets)
{
    const std::size_t expected = offsets.size();
    if (!value.IsHolding<VtStringArray>()) {
        t.warn("the dict primvar " + name + " holds an unexpected value and is skipped");

        return;
    }
    const VtStringArray& strings = value.UncheckedGet<VtStringArray>();
    if (strings.size() < expected || (cls != eGeoAttribClassDetail && strings.size() != expected)) {
        t.warn("the dict primvar " + name + " does not match its interpolation and is skipped");

        return;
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

                return;
            }
        }
        dicts.push_back(it->second);
    }
    writeDict(t, cls, name, dicts, offsets);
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
           const GeoVDBAbortFunc& aborted)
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
            // A field with no name takes the file's first grid; only that one is read, not the
            // whole file.
            std::vector<std::string> names;
            read = geoVDBFileGridNames(resolved, &names, &error) && !names.empty();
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

    std::vector<std::size_t> primOffsets;
    for (const ReadGrid& read : grids) {
        const GeoOffset off = geoAppendVDB(builder, read.grid, read.name);
        if (worldTransform) {
            const GeoMatrix4 world = geoMatrixFromUsd(*worldTransform);
            geoTransformVDB(builder, off, world);
            const GeoOffset point = builder.detail().vertexPoint(builder.detail().primitiveVertices(off).start);
            const std::array<double, 3> origin = geoTransformPoint(world, builder.detail().pointPosition(point));
            builder.setPointPosition(point, origin[0], origin[1], origin[2]);
        }
        primOffsets.push_back(std::size_t(off));
    }
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    if (GeoAttribute* path = writableAttribute(target, eGeoAttribClassPrimitive, pathDesc)) {
        for (std::size_t off : primOffsets) {
            path->setString(off, target.primPath);
        }
    }
    GeoAttributeDesc sourceDesc;
    sourceDesc.name = kGeoUsdSourceAttr;
    sourceDesc.storage = eGeoStorageInt32;
    if (GeoAttribute* source = writableAttribute(target, eGeoAttribClassPrimitive, sourceDesc)) {
        for (std::size_t off : primOffsets) {
            source->set<std::int32_t>(off, 1);
        }
    }
    GeoAttributeDesc fieldDesc;
    fieldDesc.name = kGeoUsdFieldAttr;
    fieldDesc.storage = eGeoStorageString;
    if (GeoAttribute* field = writableAttribute(target, eGeoAttribClassPrimitive, fieldDesc)) {
        for (std::size_t i = 0; i < primOffsets.size(); ++i) {
            field->setString(primOffsets[i], grids[i].field);
        }
    }

    return true;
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
    auto fail = [&](const std::string& message) {
        if (errorMessage) {
            *errorMessage = prim.GetPath().GetString() + ": " + message;
        }

        return false;
    };
    if (prim.IsA<UsdVolVolume>()) {
        if (!readVolume(prim, time, worldTransform, builder, warnings, aborted)) {
            return fail("reading the volume was aborted");
        }

        return true;
    }
    const bool isMesh = prim.IsA<UsdGeomMesh>();
    const bool isCurves = prim.IsA<UsdGeomBasisCurves>();
    const bool isPoints = prim.IsA<UsdGeomPoints>();
    if (!isMesh && !isCurves && !isPoints) {
        return fail("only meshes, basis curves, points and volumes can be unpacked, not " + prim.GetTypeName().GetString());
    }
    const UsdGeomPointBased pointBased(prim);
    VtVec3fArray points;
    pointBased.GetPointsAttr().Get(&points, time);
    VtIntArray counts;
    VtIntArray indices;
    bool asBezier = false;
    bool bezierClosed = false;
    if (isMesh) {
        const UsdGeomMesh mesh(prim);
        mesh.GetFaceVertexCountsAttr().Get(&counts, time);
        mesh.GetFaceVertexIndicesAttr().Get(&indices, time);
        std::size_t total = 0;
        for (int c : counts) {
            if (c < 3) {
                return fail("a face has fewer than three vertices");
            }
            total += std::size_t(c);
        }
        if (total != indices.size()) {
            return fail("faceVertexCounts and faceVertexIndices disagree");
        }
        for (int i : indices) {
            if (i < 0 || std::size_t(i) >= points.size()) {
                return fail("a face vertex index is out of range");
            }
        }
    } else if (isCurves) {
        const UsdGeomBasisCurves curves(prim);
        curves.GetCurveVertexCountsAttr().Get(&counts, time);
        std::size_t total = 0;
        for (int c : counts) {
            if (c < 2) {
                return fail("a curve has fewer than two vertices");
            }
            total += std::size_t(c);
        }
        if (total != points.size()) {
            return fail("curveVertexCounts does not match the point count");
        }
        TfToken curveType;
        curves.GetTypeAttr().Get(&curveType, time);
        TfToken basis(UsdGeomTokens->bezier);
        curves.GetBasisAttr().Get(&basis, time);
        TfToken wrap(UsdGeomTokens->nonperiodic);
        curves.GetWrapAttr().Get(&wrap, time);
        if (curveType == UsdGeomTokens->cubic && basis == UsdGeomTokens->bezier) {
            bezierClosed = wrap == UsdGeomTokens->periodic;
            asBezier = true;
            for (int c : counts) {
                asBezier = asBezier && geoBezierVertexCountValid(kGeoBezierDefaultOrder, bezierClosed, c);
            }
        }
        if (curveType != UsdGeomTokens->linear && !asBezier) {
            if (warnings) {
                warnings->push_back(prim.GetPath().GetString() + ": cubic curves are read as polylines through their control points");
            }
        }
        indices.resize(points.size());
        for (std::size_t i = 0; i < points.size(); ++i) {
            indices[i] = int(i);
        }
    }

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
    GeoAttributeDesc sourceDesc;
    sourceDesc.name = kGeoUsdSourceAttr;
    sourceDesc.storage = eGeoStorageInt32;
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
        GeoAttributeDesc pathDesc;
        pathDesc.name = "path";
        pathDesc.storage = eGeoStorageString;
        if (GeoAttribute* path = writableAttribute(target, eGeoAttribClassPrimitive, pathDesc)) {
            const std::string value = prim.GetPath().GetString();
            for (std::size_t off : primOffsets) {
                path->setString(off, value);
            }
        }
        if (GeoAttribute* source = writableAttribute(target, eGeoAttribClassPrimitive, sourceDesc)) {
            for (std::size_t off : primOffsets) {
                source->set<std::int32_t>(off, 1);
            }
        }
    } else if (isPoints) {
        GeoAttributeDesc pathDesc;
        pathDesc.name = "path";
        pathDesc.storage = eGeoStorageString;
        if (GeoAttribute* path = writableAttribute(target, eGeoAttribClassPoint, pathDesc)) {
            const std::string value = prim.GetPath().GetString();
            for (std::size_t off : pointOffsets) {
                path->setString(off, value);
            }
        }
        if (GeoAttribute* source = writableAttribute(target, eGeoAttribClassPoint, sourceDesc)) {
            for (std::size_t off : pointOffsets) {
                source->set<std::int32_t>(off, 1);
            }
        }
    }
    const std::vector<std::size_t> detailOffsets { 0 };

    auto classFor = [&](const TfToken& interpolation, GeoAttribClassEnum* cls) -> const std::vector<std::size_t>* {
        if (interpolation == UsdGeomTokens->constant) {
            *cls = eGeoAttribClassDetail;

            return &detailOffsets;
        }
        if (interpolation == UsdGeomTokens->uniform && !isPoints) {
            *cls = eGeoAttribClassPrimitive;

            return &primOffsets;
        }
        if (interpolation == UsdGeomTokens->vertex || interpolation == UsdGeomTokens->varying || (interpolation == UsdGeomTokens->faceVarying && isCurves)) {
            *cls = eGeoAttribClassPoint;

            return &pointOffsets;
        }
        if (interpolation == UsdGeomTokens->faceVarying && isMesh) {
            *cls = eGeoAttribClassVertex;

            return &vertexOffsets;
        }

        return nullptr;
    };

    readDictCustomData(target, prim, primOffsets);

    const UsdGeomPrimvarsAPI primvars(prim);
    std::vector<std::string> detailNames;
    for (const UsdGeomPrimvar& pv : primvars.GetPrimvarsWithValues()) {
        VtValue value;
        if (!pv.ComputeFlattened(&value, time)) {
            continue;
        }
        std::string name = pv.GetPrimvarName().GetString();
        if (name == "st") {
            name = "uv";
        } else if (name == "displayColor") {
            name = "Cd";
        }
        GeoAttribClassEnum cls = eGeoAttribClassDetail;
        const std::vector<std::size_t>* offsets = classFor(pv.GetInterpolation(), &cls);
        if (!offsets) {
            target.warn("the primvar " + name + " has an interpolation geometry cannot hold and is skipped");
            continue;
        }
        if (isDictPrimvar(pv)) {
            readDictPrimvar(target, cls, name, value, *offsets);
            continue;
        }
        readValue(target, cls, name, pv.GetTypeName(), pv.GetElementSize(), value, *offsets);
        if (cls == eGeoAttribClassDetail) {
            detailNames.push_back(name);
        }
    }

    const UsdAttribute normals = pointBased.GetNormalsAttr();
    if (normals.HasAuthoredValue()) {
        VtValue value;
        normals.Get(&value, time);
        GeoAttribClassEnum cls = eGeoAttribClassPoint;
        if (const std::vector<std::size_t>* offsets = classFor(pointBased.GetNormalsInterpolation(), &cls)) {
            readValue(target, cls, "N", normals.GetTypeName(), 1, value, *offsets);
            if (cls == eGeoAttribClassDetail) {
                detailNames.push_back("N");
            }
        }
    }
    const UsdAttribute velocities = pointBased.GetVelocitiesAttr();
    if (velocities.HasAuthoredValue()) {
        VtValue value;
        velocities.Get(&value, time);
        readValue(target, eGeoAttribClassPoint, "v", velocities.GetTypeName(), 1, value, pointOffsets);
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
        if (widths.HasAuthoredValue()) {
            VtValue value;
            widths.Get(&value, time);
            SdfValueTypeName widthsType = SdfValueTypeNames->FloatArray;
            if (value.IsHolding<VtDoubleArray>()) {
                VtDoubleArray radii = value.UncheckedGet<VtDoubleArray>();
                for (std::size_t i = 0; i < radii.size(); ++i) {
                    radii[i] *= 0.5;
                }
                value = VtValue(radii);
                widthsType = SdfValueTypeNames->DoubleArray;
            } else {
                value = VtValue::Cast<VtFloatArray>(value);
                if (value.IsHolding<VtFloatArray>()) {
                    VtFloatArray radii = value.UncheckedGet<VtFloatArray>();
                    for (std::size_t i = 0; i < radii.size(); ++i) {
                        radii[i] *= 0.5f;
                    }
                    value = VtValue(radii);
                }
            }
            GeoAttribClassEnum cls = eGeoAttribClassPoint;
            if (const std::vector<std::size_t>* offsets = classFor(interpolation, &cls)) {
                readValue(target, cls, "pscale", widthsType, 1, value, *offsets);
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

    const auto resolver = [&root](const GeoAttribute* a) {
        return [a, &root, byString = std::vector<SdfPath>(), known = std::vector<char>()](GeoOffset off) mutable -> SdfPath {
            const std::int32_t s = a->get<std::int32_t>(std::size_t(off));
            if (s < 0) {
                return SdfPath();
            }
            if (std::size_t(s) >= byString.size()) {
                byString.resize(std::size_t(s) + 1);
                known.resize(std::size_t(s) + 1, 0);
            }
            if (!known[std::size_t(s)]) {
                byString[std::size_t(s)] = resolvePathValue(a->getString(std::size_t(off)), root);
                known[std::size_t(s)] = 1;
            }

            return byString[std::size_t(s)];
        };
    };

    const GeoAttribute* pathAttr = nullptr;
    for (const char* name : { "path", "name" }) {
        const GeoAttribute* a = d.findAttribute(eGeoAttribClassPrimitive, name);
        if (a && a->storage() == eGeoStorageString && a->tupleSize() == 1 && !a->isArray()) {
            pathAttr = a;
            break;
        }
    }
    {
        const GeoAttribute* primitiveSource = usdSourceAttribute(d, eGeoAttribClassPrimitive);
        auto primitivePath = resolver(pathAttr);
        forEachLive(d.primitiveMap(), [&](GeoOffset off) {
            if (d.primitiveType(off) == eGeoPrimitivePackedUSD) {
                const SdfPath source(std::string(geoPackedUSDPath(d, off)));
                if (!source.IsEmpty() && source.IsAbsolutePath() && source.IsPrimPath()) {
                    add(source, true, false);
                }

                return;
            }
            if (pathAttr && (d.primitiveType(off) != eGeoPrimitiveVDB || pathAttr->name() != kGeoNameAttr)) {
                add(primitivePath(off), false, readFromUsd(primitiveSource, off));
            }
        });
    }

    if (const GeoAttribute* pointPath = pointPathAttribute(d)) {
        const GeoAttribute* pointSource = usdSourceAttribute(d, eGeoAttribClassPoint);
        auto pathOf = resolver(pointPath);
        forEachLive(d.pointMap(), [&](GeoOffset off) {
            add(pathOf(off), false, readFromUsd(pointSource, off));
        });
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
        } else if (!fromUsd && onInput) {
            why = eGeoUsdPlacedCollision;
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
                        const std::vector<SdfPath>& transformOnly)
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
                                     UsdGeomTokens->velocities, UsdGeomTokens->faceVertexCounts, UsdGeomTokens->faceVertexIndices, UsdGeomTokens->curveVertexCounts }) {
            const UsdAttribute attribute = prim.GetAttribute(name);
            VtValue value;
            if (attribute && attribute.Get(&value, time)) {
                input.values[name] = value;
            }
        }
        for (const UsdGeomPrimvar& primvar : UsdGeomPrimvarsAPI(prim).GetPrimvarsWithValues()) {
            VtValue value;
            if (primvar.ComputeFlattened(&value, time)) {
                input.values[primvar.GetAttr().GetName()] = value;
            }
            VtIntArray indices;
            if (primvar.IsIndexed() && primvar.GetIndices(&indices, time)) {
                input.values[TfToken(primvar.GetAttr().GetName().GetString() + ":indices")] = VtValue(indices);
            }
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
        std::vector<TfToken> names;
        for (const auto& value : input.values) {
            names.push_back(value.first);
        }
        std::sort(names.begin(), names.end());
        for (const TfToken& name : names) {
            h.append(U64(TfToken::HashFunctor()(name)));
            h.append(U64(input.values.at(name).GetHash()));
        }
        for (const auto& [name, target] : input.fields) {
            h.append(U64(TfToken::HashFunctor()(name)));
            h.append(U64(SdfPath::Hash()(target)));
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
    h.computeHash();
    scene->hash = h.value();

    return scene;
}

NATRON_NAMESPACE_EXIT
