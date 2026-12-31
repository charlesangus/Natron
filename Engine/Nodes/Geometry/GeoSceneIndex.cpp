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

#include "GeoSceneIndex.h"

#include "Engine/Geo/GeoVDBDisplayMesh.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"

#include <algorithm>
#include <chrono>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef emit
#define NATRON_GEOSCENEINDEX_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/imaging/hd/basisCurvesSchema.h>
#include <pxr/imaging/hd/basisCurvesTopologySchema.h>
#include <pxr/imaging/hd/dataSourceLocator.h>
#include <pxr/imaging/hd/extentSchema.h>
#include <pxr/imaging/hd/geomSubsetSchema.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/meshTopologySchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/primOriginSchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/purposeSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/visibilitySchema.h>
#include <pxr/imaging/hd/volumeFieldBindingSchema.h>
#include <pxr/imaging/hd/volumeFieldSchema.h>
#include <pxr/imaging/hd/xformSchema.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/sdf/reference.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xformOp.h>
#include <pxr/usd/usdVol/tokens.h>
#include <pxr/usdImaging/usdImaging/primvarUtils.h>
#ifdef NATRON_GEOSCENEINDEX_CPP_RESTORE_EMIT
#undef NATRON_GEOSCENEINDEX_CPP_RESTORE_EMIT
#define emit
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {

const std::string kPrimvarsPrefix("primvars:");
const std::string kIndicesSuffix(":indices");
const std::string kFieldPrefix("field:");

const TfToken&
openvdbAssetType()
{
    static const TfToken type("openvdbAsset");

    return type;
}

// The Hydra prim type of a spec's typeName; empty for the prims only served as ancestors.
TfToken
hydraType(const TfToken& usdType)
{
    static const TfToken mesh("Mesh"), curves("BasisCurves"), points("Points"), subset("GeomSubset"), instancer("PointInstancer"), volume("Volume"), field("OpenVDBAsset");
    if (usdType == volume) {
        return HdPrimTypeTokens->volume;
    }
    if (usdType == field) {
        return openvdbAssetType();
    }
    if (usdType == instancer) {
        return HdPrimTypeTokens->instancer;
    }
    if (usdType == mesh) {
        return HdPrimTypeTokens->mesh;
    }
    if (usdType == curves) {
        return HdPrimTypeTokens->basisCurves;
    }
    if (usdType == points) {
        return HdPrimTypeTokens->points;
    }
    if (usdType == subset) {
        return HdPrimTypeTokens->geomSubset;
    }

    return TfToken();
}

bool
servedKind(GeoUsdPrimKindEnum kind)
{
    return kind == eGeoUsdPrimMesh || kind == eGeoUsdPrimCurves || kind == eGeoUsdPrimBezierCurves || kind == eGeoUsdPrimBezierCurvesClosed || kind == eGeoUsdPrimPoints
        || kind == eGeoUsdPrimInstancer || kind == eGeoUsdPrimNativeInstances || kind == eGeoUsdPrimVolume;
}

bool
instancePrimvarOf(const TfToken& property,
                  TfToken* primvar)
{
    if (property == UsdGeomTokens->positions) {
        *primvar = HdInstancerTokens->instanceTranslations;
    } else if (property == UsdGeomTokens->orientations) {
        *primvar = HdInstancerTokens->instanceRotations;
    } else if (property == UsdGeomTokens->scales) {
        *primvar = HdInstancerTokens->instanceScales;
    } else {
        return false;
    }

    return true;
}

template <typename T>
bool
fieldAs(const GeoUsdConvert& convert,
        const SdfPath& path,
        const TfToken& name,
        T* out)
{
    VtValue v;
    if (!convert.field(path, name, &v) || !v.IsHolding<T>()) {
        return false;
    }
    *out = v.UncheckedGet<T>();

    return true;
}

// One attribute's default, from the partition's shared values when it is built from the detail.
VtValue
attributeValue(const GeoUsdConvert& convert,
               const GeoUsdValueMap* values,
               const SdfPath& attrPath)
{
    if (values) {
        const auto it = values->find(attrPath);
        if (it != values->end()) {
            return it->second;
        }
    }
    VtValue v;
    if (convert.specType(attrPath) != SdfSpecTypeAttribute || !convert.field(attrPath, SdfFieldKeys->Default, &v) || v.IsHolding<SdfValueBlock>()) {
        return VtValue();
    }

    return v;
}

template <typename T>
bool
attributeAs(const GeoUsdConvert& convert,
            const GeoUsdValueMap* values,
            const SdfPath& attrPath,
            T* out)
{
    const VtValue v = attributeValue(convert, values, attrPath);
    if (!v.IsHolding<T>()) {
        return false;
    }
    *out = v.UncheckedGet<T>();

    return true;
}

// The file of the field prim at @p field, resolved as UsdImaging resolves an asset attribute, since
// Storm opens the resolved path only. Empty when the field has no file or it resolves to nothing.
SdfAssetPath
fieldFile(const GeoUsdConvert& convert,
          const GeoUsdValueMap* values,
          const SdfPath& field)
{
    SdfAssetPath file;
    if (!attributeAs(convert, values, field.AppendProperty(UsdVolTokens->filePath), &file) || file.GetAssetPath().empty()) {
        return SdfAssetPath();
    }
    const std::string resolved = ArGetResolver().Resolve(file.GetAssetPath()).GetPathString();
    if (resolved.empty()) {
        return SdfAssetPath();
    }

    return SdfAssetPath(file.GetAssetPath(), resolved);
}

// Reads a convert's partition values; update() passes one that charges the reads to geoValues.
using ValuesReader = std::function<std::shared_ptr<const GeoUsdValueMap>(const GeoUsdConvert&, std::size_t)>;

// The resolved files of the field prims update() has met, by convert path, each resolved once.
using FieldFiles = std::unordered_map<SdfPath, SdfAssetPath, SdfPath::Hash>;

// The Hydra type the spec at @p path of type @p usdType is served as, empty when it is not served.
// A volume, at the top or inside a prototype, is judged by the partition of the convert that builds
// it, which holds its grids, and is served only when it draws as a volume: the others are drawn as
// isosurfaces at the volume's path. A field with no file to read is left out, as Storm would find
// nothing to draw from it; its file is resolved into @p files unless already there.
TfToken
servedType(const GeoUsdConvert& convert,
           const SdfPath& path,
           const TfToken& usdType,
           const ValuesReader& valuesOf,
           FieldFiles* files)
{
    const TfToken type = hydraType(usdType);
    if (type != HdPrimTypeTokens->volume && type != openvdbAssetType()) {
        return type;
    }
    const GeoUsdConvert* owner = convert.specOwner(path);
    const int partition = owner ? owner->specPartition(path) : -1;
    if (partition < 0) {
        return TfToken();
    }
    const std::size_t p = std::size_t(partition);
    if (owner->partitionKind(p) != eGeoUsdPrimVolume || geoVDBVolumeDisplaysAsSurface(*owner->detail(), owner->partitionPrimitives(p))) {
        return TfToken();
    }
    if (type == openvdbAssetType()) {
        auto file = files->find(path);
        if (file == files->end()) {
            file = files->emplace(path, fieldFile(*owner, valuesOf(*owner, p).get(), path)).first;
        }
        if (file->second.GetAssetPath().empty()) {
            return TfToken();
        }
    }

    return type;
}

// The convert and partition building the volume prim spec at @p path, of type @p usdType, at the
// top or inside a prototype; false for any other spec.
bool
volumePartition(const GeoUsdConvert& convert,
                const SdfPath& path,
                const TfToken& usdType,
                const GeoUsdConvert** owner,
                std::size_t* partition)
{
    if (hydraType(usdType) != HdPrimTypeTokens->volume) {
        return false;
    }
    const GeoUsdConvert* o = convert.specOwner(path);
    const int p = o ? o->specPartition(path) : -1;
    if (p < 0 || o->partitionKind(std::size_t(p)) != eGeoUsdPrimVolume) {
        return false;
    }
    *owner = o;
    *partition = std::size_t(p);

    return true;
}

// Whether the spec at @p path, of type @p usdType, is a volume inside a prototype drawn as an
// isosurface. The isosurface is drawn at the volume's path through the prototype's instancer, which
// takes the instancedBy and prototype-relative xform every prototype prim carries, so such a
// volume is kept as a typeless prim carrying them. A volume outside any prototype needs no such
// prim: its isosurface carries its own world transform.
bool
isosurfaceInPrototype(const GeoUsdConvert& convert,
                      const SdfPath& path,
                      const TfToken& usdType)
{
    const GeoUsdConvert* owner = nullptr;
    std::size_t partition = 0;

    return volumePartition(convert, path, usdType, &owner, &partition) && owner != &convert
        && geoVDBVolumeDisplaysAsSurface(*owner->detail(), owner->partitionPrimitives(partition));
}

// The flattened local transform of the prim spec at @p path, from its xformOpOrder.
GfMatrix4d
localTransform(const GeoUsdConvert& convert,
               const SdfPath& path,
               bool* resetsXformStack,
               const GeoUsdValueMap* values = nullptr)
{
    static const std::string invertPrefix("!invert!");
    GfMatrix4d local(1.0);
    *resetsXformStack = false;
    VtTokenArray order;
    if (!attributeAs(convert, values, path.AppendProperty(UsdGeomTokens->xformOpOrder), &order)) {
        return local;
    }
    for (const TfToken& op : order) {
        if (op == UsdGeomXformOpTypes->resetXformStack) {
            *resetsXformStack = true;
            local.SetIdentity();
            continue;
        }
        std::string name = op.GetString();
        const bool inverse = TfStringStartsWith(name, invertPrefix);
        if (inverse) {
            name.erase(0, invertPrefix.size());
        }
        // xformOp:<opType>[:<suffix>]
        const std::vector<std::string> parts = TfStringSplit(name, ":");
        if (parts.size() < 2) {
            continue;
        }
        const UsdGeomXformOp::Type type = UsdGeomXformOp::GetOpTypeEnum(TfToken(parts[1]));
        const VtValue value = attributeValue(convert, values, path.AppendProperty(TfToken(name)));
        if (type == UsdGeomXformOp::TypeInvalid || value.IsEmpty()) {
            continue;
        }
        // Ops apply in order to row vectors, so each one goes on the left of those before it.
        local = UsdGeomXformOp::GetOpTransform(type, value, inverse) * local;
    }

    return local;
}

HdDataSourceLocator
primvarLocator(const TfToken& name)
{
    return HdPrimvarsSchema::GetDefaultLocator().Append(name);
}

// The Hydra primvar an attribute feeds, and the interpolation it has without the metadata.
bool
primvarOf(const TfToken& property,
          TfToken* primvar,
          TfToken* fallbackInterpolation)
{
    if (property == UsdGeomTokens->points || property == UsdGeomTokens->normals || property == UsdGeomTokens->widths) {
        *primvar = property;
        *fallbackInterpolation = UsdGeomTokens->vertex;

        return true;
    }
    const std::string& s = property.GetString();
    if (!TfStringStartsWith(s, kPrimvarsPrefix) || TfStringEndsWith(s, kIndicesSuffix)) {
        return false;
    }
    *primvar = TfToken(s.substr(kPrimvarsPrefix.size()));
    *fallbackInterpolation = UsdGeomTokens->constant;

    return true;
}

// Where a change of @p property shows in a prim of Hydra type @p type. False when nothing
// served depends on it (the flattened xform, visibility and purpose are compared on their own).
bool
locatorOf(const TfToken& type,
          const TfToken& property,
          HdDataSourceLocator* locator)
{
    const std::string& s = property.GetString();
    TfToken primvar, interpolation;
    if (primvarOf(property, &primvar, &interpolation)) {
        *locator = primvarLocator(primvar);

        return true;
    }
    if (TfStringStartsWith(s, kPrimvarsPrefix) && TfStringEndsWith(s, kIndicesSuffix)) {
        *locator = primvarLocator(TfToken(s.substr(kPrimvarsPrefix.size(), s.size() - kPrimvarsPrefix.size() - kIndicesSuffix.size())));

        return true;
    }
    if (property == UsdGeomTokens->xformOpOrder || TfStringStartsWith(s, "xformOp:") || property == UsdGeomTokens->visibility || property == UsdGeomTokens->purpose || property == UsdGeomTokens->familyName || TfStringStartsWith(s, "subsetFamily:")) {
        return false;
    }
    if (property == UsdGeomTokens->extent) {
        *locator = HdExtentSchema::GetDefaultLocator();

        return true;
    }
    if (type == openvdbAssetType()) {
        *locator = HdVolumeFieldSchema::GetDefaultLocator();

        return true;
    }
    if (type == HdPrimTypeTokens->volume && TfStringStartsWith(s, kFieldPrefix)) {
        // The binding also depends on which fields are served, so update() compares it whole.
        return false;
    }
    if (type == HdPrimTypeTokens->mesh) {
        if (property == UsdGeomTokens->faceVertexCounts || property == UsdGeomTokens->faceVertexIndices || property == UsdGeomTokens->holeIndices || property == UsdGeomTokens->orientation) {
            *locator = HdMeshSchema::GetTopologyLocator();

            return true;
        }
        if (property == UsdGeomTokens->subdivisionScheme) {
            *locator = HdMeshSchema::GetSubdivisionSchemeLocator();

            return true;
        }
        if (property == UsdGeomTokens->doubleSided) {
            *locator = HdMeshSchema::GetDoubleSidedLocator();

            return true;
        }
    } else if (type == HdPrimTypeTokens->basisCurves) {
        if (property == UsdGeomTokens->curveVertexCounts || property == UsdGeomTokens->basis || property == UsdGeomTokens->type || property == UsdGeomTokens->wrap) {
            *locator = HdBasisCurvesSchema::GetTopologyLocator();

            return true;
        }
    } else if (type == HdPrimTypeTokens->geomSubset) {
        if (property == UsdGeomTokens->elementType || property == UsdGeomTokens->indices) {
            *locator = HdGeomSubsetSchema::GetDefaultLocator();

            return true;
        }
    } else if (type == HdPrimTypeTokens->instancer) {
        if (instancePrimvarOf(property, &primvar)) {
            *locator = primvarLocator(primvar);

            return true;
        }
        if (property == UsdGeomTokens->protoIndices) {
            *locator = HdInstancerTopologySchema::GetDefaultLocator().Append(HdInstancerTopologySchemaTokens->instanceIndices);

            return true;
        }
        if (property == UsdGeomTokens->prototypes) {
            // instanceIndices holds one array per prototype, so it moves with them.
            *locator = HdInstancerTopologySchema::GetDefaultLocator();

            return true;
        }
    }
    *locator = HdDataSourceLocator::EmptyLocator();

    return true;
}

// Every locator a prim of @p type serves from its partition.
HdDataSourceLocatorSet
partitionLocators(const TfToken& type)
{
    HdDataSourceLocatorSet set;
    if (type == HdPrimTypeTokens->geomSubset) {
        set.insert(HdGeomSubsetSchema::GetDefaultLocator());

        return set;
    }
    if (type == openvdbAssetType()) {
        set.insert(HdVolumeFieldSchema::GetDefaultLocator());

        return set;
    }
    if (type == HdPrimTypeTokens->volume) {
        set.insert(HdExtentSchema::GetDefaultLocator());
        set.insert(HdVolumeFieldBindingSchema::GetDefaultLocator());

        return set;
    }
    set.insert(HdPrimvarsSchema::GetDefaultLocator());
    set.insert(HdExtentSchema::GetDefaultLocator());
    if (type == HdPrimTypeTokens->mesh) {
        set.insert(HdMeshSchema::GetDefaultLocator());
    } else if (type == HdPrimTypeTokens->basisCurves) {
        set.insert(HdBasisCurvesSchema::GetDefaultLocator());
    } else if (type == HdPrimTypeTokens->instancer) {
        set.insert(HdInstancerTopologySchema::GetDefaultLocator());
    }

    return set;
}

// A prim holding native instances: the roots under its class child, and its instanceable children
// with an internal reference to one of them, as convert paths.
struct NativeInstancing {
    SdfPathVector prototypes;
    SdfPathVector instances;
    VtIntArray protoIndices;
};

bool
nativeInstancing(const GeoUsdConvert& convert,
                 const SdfPath& path,
                 NativeInstancing* out)
{
    TfTokenVector children;
    if (!fieldAs(convert, path, SdfChildrenKeys->PrimChildren, &children)) {
        return false;
    }
    NativeInstancing native;
    bool found = false;
    for (const TfToken& name : children) {
        const SdfPath child = path.AppendChild(name);
        SdfSpecifier specifier = SdfSpecifierDef;
        if (!found && fieldAs(convert, child, SdfFieldKeys->Specifier, &specifier) && specifier == SdfSpecifierClass) {
            TfTokenVector roots;
            fieldAs(convert, child, SdfChildrenKeys->PrimChildren, &roots);
            for (const TfToken& root : roots) {
                native.prototypes.push_back(child.AppendChild(root));
            }
            found = true;
        }
    }
    if (!found) {
        return false;
    }
    for (const TfToken& name : children) {
        const SdfPath child = path.AppendChild(name);
        bool instanceable = false;
        SdfReferenceListOp references;
        if (!fieldAs(convert, child, SdfFieldKeys->Instanceable, &instanceable) || !instanceable || !fieldAs(convert, child, SdfFieldKeys->References, &references)) {
            continue;
        }
        for (const SdfReference& reference : references.GetPrependedItems()) {
            if (!reference.GetAssetPath().empty()) {
                continue;
            }
            const auto it = std::find(native.prototypes.begin(), native.prototypes.end(), reference.GetPrimPath());
            if (it != native.prototypes.end()) {
                native.instances.push_back(child);
                native.protoIndices.push_back(int(it - native.prototypes.begin()));
                break;
            }
        }
    }
    *out = std::move(native);

    return true;
}

VtMatrix4dArray
instanceTransforms(const GeoUsdConvert& convert,
                   const GeoUsdValueMap* values,
                   const SdfPathVector& instances)
{
    VtMatrix4dArray transforms(instances.size());
    for (std::size_t i = 0; i < instances.size(); ++i) {
        bool resets = false;
        transforms[i] = localTransform(convert, instances[i], &resets, values);
    }

    return transforms;
}

// The content hash of the detail each prototype of an instancing partition is converted from,
// keyed by the prototype's root path. A prototype whose hash and path held, under the same
// options, converts to the same prims.
std::map<SdfPath, U64>
prototypeHashes(const GeoUsdConvert& convert,
                std::size_t partition,
                const ValuesReader& valuesOf)
{
    std::map<SdfPath, U64> hashes;
    const SdfPath instancer = convert.partitionPath(partition);
    SdfPathVector roots;
    VtIntArray protoIndices;
    NativeInstancing native;
    if (convert.partitionKind(partition) == eGeoUsdPrimNativeInstances) {
        if (!nativeInstancing(convert, instancer, &native)) {
            return hashes;
        }
        roots = native.prototypes;
        protoIndices = native.protoIndices;
    } else {
        SdfPathListOp targets;
        if (!fieldAs(convert, instancer.AppendProperty(UsdGeomTokens->prototypes), SdfFieldKeys->TargetPaths, &targets)) {
            return hashes;
        }
        roots = targets.GetExplicitItems();
        attributeAs(convert, valuesOf(convert, partition).get(), instancer.AppendProperty(UsdGeomTokens->protoIndices), &protoIndices);
    }
    const std::vector<std::size_t>& primitives = convert.partitionPrimitives(partition);
    const std::size_t n = std::min(primitives.size(), protoIndices.size());
    for (std::size_t i = 0; i < n && hashes.size() < roots.size(); ++i) {
        const int k = protoIndices[i];
        if (k < 0 || std::size_t(k) >= roots.size() || hashes.count(roots[std::size_t(k)])) {
            continue;
        }
        const GeoDetailConstPtr contained = geoPackedDetail(*convert.detail(), GeoOffset(primitives[i]));
        hashes.emplace(roots[std::size_t(k)], contained ? contained->contentHash() : U64(0));
    }

    return hashes;
}

HdContainerDataSourceHandle
instancedBySource(const SdfPath& instancer,
                  const SdfPath& prototypeRoot)
{
    return HdInstancedBySchema::Builder()
        .SetPaths(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(VtArray<SdfPath>(1, instancer)))
        .SetPrototypeRoots(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(VtArray<SdfPath>(1, prototypeRoot)))
        .Build();
}

bool
sameField(const GeoUsdConvert& a,
          const SdfPath& pa,
          const GeoUsdConvert& b,
          const SdfPath& pb,
          const TfToken& name)
{
    VtValue va, vb;
    const bool ha = a.field(pa, name, &va);
    const bool hb = b.field(pb, name, &vb);

    return ha == hb && va == vb;
}

bool
sameAttribute(const GeoUsdConvert& a,
              const GeoUsdValueMap* va,
              const SdfPath& pa,
              const GeoUsdConvert& b,
              const GeoUsdValueMap* vb,
              const SdfPath& pb)
{
    if (a.specType(pa) != b.specType(pb)) {
        return false;
    }
    if (a.specType(pa) != SdfSpecTypeAttribute) {
        return true;
    }

    return sameField(a, pa, b, pb, SdfFieldKeys->TypeName) && sameField(a, pa, b, pb, UsdGeomTokens->interpolation) && sameField(a, pa, b, pb, UsdGeomTokens->elementSize) && attributeValue(a, va, pa) == attributeValue(b, vb, pb);
}

// Whether two converts of the same detail author the same specs and values.
bool
sameOptions(const GeoUsdConvertOptions& a,
            const GeoUsdConvertOptions& b)
{
    return a.rootPath == b.rootPath && a.packedMode == b.packedMode && a.defaultPointWidth == b.defaultPointWidth && a.inputScene == b.inputScene;
}

const char* const kViewportLodAttr = "viewportlod";

const char*
viewportLodName(GeoSceneIndex::ViewportLodEnum lod)
{
    switch (lod) {
    case GeoSceneIndex::eViewportLodFull:
        return "full";
    case GeoSceneIndex::eViewportLodPoints:
        return "points";
    case GeoSceneIndex::eViewportLodBox:
        return "box";
    case GeoSceneIndex::eViewportLodCentroid:
        return "centroid";
    case GeoSceneIndex::eViewportLodHidden:
        return "hidden";
    }

    return "full";
}

// Leaves @p lod alone for an empty or unknown name, so the next source of the level can answer.
bool
parseViewportLod(std::string_view name,
                 GeoSceneIndex::ViewportLodEnum* lod)
{
    for (const GeoSceneIndex::ViewportLodEnum l : { GeoSceneIndex::eViewportLodFull, GeoSceneIndex::eViewportLodPoints, GeoSceneIndex::eViewportLodBox, GeoSceneIndex::eViewportLodCentroid, GeoSceneIndex::eViewportLodHidden }) {
        if (name == viewportLodName(l)) {
            *lod = l;

            return true;
        }
    }

    return false;
}

// The level of detail a USD prim asks for: primvars:viewportlod, which also names the levels
// drawMode cannot, else model:drawMode.
bool
usdViewportLod(const GeoUsdConvert& convert,
               const SdfPath& path,
               GeoSceneIndex::ViewportLodEnum* lod)
{
    static const TfToken primvar("primvars:viewportlod");
    const SdfPath primvarPath = path.AppendProperty(primvar);
    if (convert.hasSpec(primvarPath)) {
        const VtValue v = attributeValue(convert, nullptr, primvarPath);
        if (v.IsHolding<std::string>() && parseViewportLod(v.UncheckedGet<std::string>(), lod)) {
            return true;
        }
        if (v.IsHolding<TfToken>() && parseViewportLod(v.UncheckedGet<TfToken>().GetString(), lod)) {
            return true;
        }
        if (v.IsHolding<VtStringArray>() && v.UncheckedGet<VtStringArray>().size() == 1 && parseViewportLod(v.UncheckedGet<VtStringArray>()[0], lod)) {
            return true;
        }
    }
    const SdfPath drawModePath = path.AppendProperty(UsdGeomTokens->modelDrawMode);
    TfToken drawMode;
    if (!convert.hasSpec(drawModePath) || !attributeAs(convert, nullptr, drawModePath, &drawMode)) {
        return false;
    }
    // There are no card textures to draw, so cards fall back to the bounds they would sit on.
    if (drawMode == UsdGeomTokens->bounds || drawMode == UsdGeomTokens->cards) {
        *lod = GeoSceneIndex::eViewportLodBox;

        return true;
    }
    if (drawMode == UsdGeomTokens->origin) {
        *lod = GeoSceneIndex::eViewportLodCentroid;

        return true;
    }

    return false;
}

bool
mayHaveUsdViewportLod(const GeoUsdConvert& convert,
                      const SdfPath& path)
{
    static const TfToken primvar("primvars:viewportlod");

    return convert.hasSpec(path.AppendProperty(primvar)) || convert.hasSpec(path.AppendProperty(UsdGeomTokens->modelDrawMode));
}

// Each instance's level of detail, false and @p lods empty when every instance draws in full.
// @p roots are the prototype roots' convert paths, empty where a root has no prim; @p instancePrims
// the instance prims of native instances, else null; @p primitives the packed primitives of a
// partition served at the top, else null. @p readProtoIndices is only called when some level is set.
bool
instanceLods(const GeoUsdConvert& c,
             const SdfPathVector& roots,
             const SdfPathVector* instancePrims,
             const std::vector<std::size_t>* primitives,
             const std::function<VtIntArray()>& readProtoIndices,
             VtIntArray* protoIndices,
             std::vector<GeoSceneIndex::ViewportLodEnum>* lods)
{
    lods->clear();
    const GeoAttribute* detailLods = nullptr;
    if (primitives && c.detail()) {
        detailLods = c.detail()->findAttribute(eGeoAttribClassPrimitive, kViewportLodAttr);
        if (detailLods && detailLods->storage() != eGeoStorageString) {
            detailLods = nullptr;
        }
    }
    const std::size_t prototypeCount = roots.size();
    std::vector<GeoSceneIndex::ViewportLodEnum> rootLods(prototypeCount, GeoSceneIndex::eViewportLodFull);
    bool any = detailLods != nullptr;
    for (std::size_t k = 0; k < prototypeCount; ++k) {
        if (!roots[k].IsEmpty() && usdViewportLod(c, roots[k], &rootLods[k])) {
            any = any || rootLods[k] != GeoSceneIndex::eViewportLodFull;
        }
    }
    if (!any && instancePrims) {
        any = std::any_of(instancePrims->begin(), instancePrims->end(), [&](const SdfPath& p) {
            return mayHaveUsdViewportLod(c, p);
        });
    }
    if (!any) {
        return false;
    }

    *protoIndices = readProtoIndices();
    const std::size_t n = protoIndices->size();
    const bool byPrimitive = detailLods && primitives->size() == n;
    const bool byInstancePrim = instancePrims && instancePrims->size() == n;
    lods->assign(n, GeoSceneIndex::eViewportLodFull);
    bool split = false;
    for (std::size_t i = 0; i < n; ++i) {
        const int k = (*protoIndices)[i];
        GeoSceneIndex::ViewportLodEnum lod = (k >= 0 && std::size_t(k) < prototypeCount) ? rootLods[std::size_t(k)] : GeoSceneIndex::eViewportLodFull;
        if (byInstancePrim) {
            usdViewportLod(c, (*instancePrims)[i], &lod);
        }
        if (byPrimitive) {
            parseViewportLod(detailLods->getString((*primitives)[i]), &lod);
        }
        (*lods)[i] = lod;
        split = split || lod != GeoSceneIndex::eViewportLodFull;
    }
    if (!split) {
        lods->clear();
    }

    return split;
} // instanceLods

using TimingClock = std::chrono::steady_clock;

double
millisecondsSince(TimingClock::time_point start)
{
    return std::chrono::duration<double, std::milli>(TimingClock::now() - start).count();
}

// Reports one phase of update() when it ends or goes out of scope; reads no clock with no callback.
class PhaseTimer {
public:
    PhaseTimer(const GeoSceneIndex::TimingCallback& callback,
               const char* phase)
        : _callback(callback)
        , _phase(callback ? phase : nullptr)
    {
        if (_phase) {
            _start = TimingClock::now();
        }
    }

    PhaseTimer(const PhaseTimer&) = delete;
    PhaseTimer& operator=(const PhaseTimer&) = delete;

    ~PhaseTimer()
    {
        stop();
    }

    // Reports the phase less @p excludedMs spent in work reported under another phase.
    void stop(double excludedMs = 0.)
    {
        if (_phase) {
            _callback(_phase, millisecondsSince(_start) - excludedMs);
            _phase = nullptr;
        }
    }

private:
    const GeoSceneIndex::TimingCallback& _callback;
    const char* _phase;
    TimingClock::time_point _start;
};

} // anon namespace

struct GeoSceneIndex::Prim {
    // The convert path; empty for the prefix's own ancestors.
    SdfPath source;
    TfToken type;
    int partition = -1;
    GfMatrix4d world { 1.0 };
    bool visible = true;
    TfToken purpose;
    SdfPathVector children;
    TfTokenVector properties;
    // An instancer's prototype roots in protoIndices order, as index paths.
    SdfPathVector prototypes;
    // An instancer standing for native instances: the instance prims, as convert paths, and the
    // prototype each one references.
    bool native = false;
    SdfPathVector instances;
    VtIntArray protoIndices;
    // Inside a prototype: the nearest instancer and that prototype's root, as index paths, and
    // the root of the outermost prototype, as a convert path.
    SdfPath instancer;
    SdfPath prototypeRoot;
    SdfPath outerPrototype;
    // An instancer some of whose instances are not drawn in full: each instance's index in
    // prototypes, -1 when hidden. Empty when every instance draws its prototype.
    VtIntArray lodSlots;
    // A stand-in prototype: how it draws the prototype rooted at lodPrototype (an index path).
    ViewportLodEnum lod = eViewportLodFull;
    SdfPath lodPrototype;
    // A volume: each served field's name, from its field:<name> relationship, and index path.
    std::vector<std::pair<TfToken, SdfPath>> fieldBinding;
    // A field: its file, resolved.
    SdfAssetPath fieldFile;

    mutable std::once_flag built;
    mutable HdContainerDataSourceHandle dataSource;
};

struct GeoSceneIndex::Snapshot {
    std::shared_ptr<GeoUsdConvert> convert;
    // Ordered, so a walk visits parents before children.
    std::map<SdfPath, std::unique_ptr<Prim>> prims;

    const Prim* find(const SdfPath& path) const
    {
        const auto it = prims.find(path);

        return it == prims.end() ? nullptr : it->second.get();
    }

    HdContainerDataSourceHandle build(const Prim& prim) const;
    // Whether a preview transform moves @p prim: a prototype's prims follow their instancer, and
    // a typeless prim draws nothing, every descendant resetting the xform stack.
    static bool previewMoves(const Prim& prim);
    HdContainerDataSourceHandle buildPrimvars(const Prim& prim, const GeoUsdValueMap* values) const;
    HdContainerDataSourceHandle buildInstancePrimvars(const Prim& prim, const GeoUsdValueMap* values) const;
    HdContainerDataSourceHandle buildInstancerTopology(const Prim& prim, const VtIntArray& protoIndices) const;
    HdContainerDataSourceHandle buildStandIn(const Prim& prim) const;
    HdContainerDataSourceHandle buildVolumeField(const Prim& prim) const;
    void gatherNested(const SdfPath& instancerPath,
                      const GfMatrix4d& toRoot,
                      const std::function<void(const SdfPath&, const SdfPath&, const GfMatrix4d&)>& gather) const;
    void splitByViewportLod(const SdfPath& instancerPath, const ValuesReader& valuesOf);
};

struct GeoSceneIndex::Bindings {
    struct Subset {
        VtIntArray faces;
        HdContainerDataSourceHandle dataSource;
    };

    SdfPath material;
    TfToken subsetName;
    // The materialBindings container every bound prim carries, and a prim-level container holding
    // only it, which a whole mesh's own data source is overlaid with.
    HdContainerDataSourceHandle bindings;
    HdContainerDataSourceHandle bound;
    std::set<SdfPath> meshes;
    std::map<SdfPath, Subset> subsets;

    const Subset* findSubset(const SdfPath& path) const
    {
        const auto it = subsets.find(path);

        return it == subsets.end() ? nullptr : &it->second;
    }

    /**
     * The notices that turn the prims @p before serves into those @p after serves. @p rebuilt
     * tells whether the same notices add the prim at a path, which then needs no dirty and has
     * its subset added afresh; @p dropped tells whether they remove it, with its subset.
     **/
    static void diff(const Bindings* before,
                     const Bindings* after,
                     const std::function<bool(const SdfPath&)>& rebuilt,
                     const std::function<bool(const SdfPath&)>& dropped,
                     HdSceneIndexObserver::RemovedPrimEntries* removed,
                     HdSceneIndexObserver::AddedPrimEntries* added,
                     HdSceneIndexObserver::DirtiedPrimEntries* dirtied);
};

void
GeoSceneIndex::Bindings::diff(const Bindings* before,
                              const Bindings* after,
                              const std::function<bool(const SdfPath&)>& rebuilt,
                              const std::function<bool(const SdfPath&)>& dropped,
                              HdSceneIndexObserver::RemovedPrimEntries* removed,
                              HdSceneIndexObserver::AddedPrimEntries* added,
                              HdSceneIndexObserver::DirtiedPrimEntries* dirtied)
{
    static const std::set<SdfPath> noMeshes;
    static const std::map<SdfPath, Subset> noSubsets;
    const std::set<SdfPath>& meshesBefore = before ? before->meshes : noMeshes;
    const std::set<SdfPath>& meshesAfter = after ? after->meshes : noMeshes;
    const bool sameMaterial = before && after && (before->material == after->material);

    std::set<SdfPath> meshes(meshesBefore.begin(), meshesBefore.end());
    meshes.insert(meshesAfter.begin(), meshesAfter.end());
    for (const SdfPath& mesh : meshes) {
        const bool wasBound = meshesBefore.count(mesh) > 0;
        const bool isBound = meshesAfter.count(mesh) > 0;
        if (((wasBound != isBound) || !sameMaterial) && !rebuilt(mesh) && !dropped(mesh)) {
            dirtied->emplace_back(mesh, HdDataSourceLocatorSet { HdMaterialBindingsSchema::GetDefaultLocator() });
        }
    }

    const std::map<SdfPath, Subset>& subsetsBefore = before ? before->subsets : noSubsets;
    const std::map<SdfPath, Subset>& subsetsAfter = after ? after->subsets : noSubsets;
    for (const auto& entry : subsetsBefore) {
        if (!subsetsAfter.count(entry.first) && !dropped(entry.first.GetParentPath())) {
            removed->emplace_back(entry.first);
        }
    }
    for (const auto& entry : subsetsAfter) {
        const auto was = subsetsBefore.find(entry.first);
        if ((was == subsetsBefore.end()) || rebuilt(entry.first.GetParentPath())) {
            added->emplace_back(entry.first, HdPrimTypeTokens->geomSubset);
        } else {
            HdDataSourceLocatorSet locators;
            if (was->second.faces != entry.second.faces) {
                locators.insert(HdGeomSubsetSchema::GetDefaultLocator());
            }
            if (!sameMaterial) {
                locators.insert(HdMaterialBindingsSchema::GetDefaultLocator());
            }
            if (!locators.IsEmpty()) {
                dirtied->emplace_back(entry.first, locators);
            }
        }
    }
} // GeoSceneIndex::Bindings::diff

struct GeoSceneIndex::Prepared {
    // The snapshot served when this was prepared; the preparation is stale once another is.
    std::shared_ptr<const Snapshot> base;
    // Null when empty.
    std::shared_ptr<const Snapshot> next;
    // The convert asked for, null for none or a rejected one.
    std::shared_ptr<GeoUsdConvert> convert;
    HdSceneIndexObserver::RemovedPrimEntries removed;
    HdSceneIndexObserver::AddedPrimEntries added;
    HdSceneIndexObserver::DirtiedPrimEntries dirtied;
    DirtyCounts dirtyKinds;
    // The convert asked for was already served when this was prepared.
    bool empty = true;
};

HdContainerDataSourceHandle
GeoSceneIndex::Snapshot::buildInstancePrimvars(const Prim& prim,
                                               const GeoUsdValueMap* values) const
{
    TfTokenVector names;
    std::vector<HdDataSourceBaseHandle> sources;
    for (const TfToken& property : prim.properties) {
        TfToken primvar;
        if (!instancePrimvarOf(property, &primvar)) {
            continue;
        }
        const VtValue value = attributeValue(*convert, values, prim.source.AppendProperty(property));
        if (value.IsEmpty()) {
            continue;
        }
        names.push_back(primvar);
        sources.push_back(HdPrimvarSchema::Builder()
                              .SetPrimvarValue(HdRetainedSampledDataSource::New(value))
                              .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->instance))
                              .Build());
    }

    return HdPrimvarsSchema::BuildRetained(names.size(), names.data(), sources.data());
}

HdContainerDataSourceHandle
GeoSceneIndex::Snapshot::buildInstancerTopology(const Prim& prim,
                                                const VtIntArray& protoIndices) const
{
    std::vector<VtIntArray> perPrototype(prim.prototypes.size());
    const VtIntArray& slots = prim.lodSlots.empty() ? protoIndices : prim.lodSlots;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const int k = slots[i];
        if (k >= 0 && std::size_t(k) < perPrototype.size()) {
            perPrototype[std::size_t(k)].push_back(int(i));
        }
    }
    // One array per prototype even when empty, so an instancer with no instances still has a topology.
    std::vector<HdDataSourceBaseHandle> indices;
    indices.reserve(perPrototype.size());
    for (const VtIntArray& a : perPrototype) {
        indices.push_back(HdRetainedTypedSampledDataSource<VtIntArray>::New(a));
    }
    const VtArray<SdfPath> roots(prim.prototypes.begin(), prim.prototypes.end());

    return HdInstancerTopologySchema::Builder()
        .SetPrototypes(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(roots))
        .SetInstanceIndices(HdRetainedSmallVectorDataSource::New(indices.size(), indices.data()))
        .Build();
}

HdContainerDataSourceHandle
GeoSceneIndex::Snapshot::buildPrimvars(const Prim& prim,
                                       const GeoUsdValueMap* values) const
{
    const GeoUsdConvert& c = *convert;
    TfTokenVector names;
    std::vector<HdDataSourceBaseHandle> sources;
    for (const TfToken& property : prim.properties) {
        TfToken primvar, interpolation;
        if (!primvarOf(property, &primvar, &interpolation)) {
            continue;
        }
        const SdfPath attrPath = prim.source.AppendProperty(property);
        const VtValue value = attributeValue(c, values, attrPath);
        if (value.IsEmpty()) {
            continue;
        }
        fieldAs(c, attrPath, UsdGeomTokens->interpolation, &interpolation);
        TfToken typeName;
        fieldAs(c, attrPath, SdfFieldKeys->TypeName, &typeName);
        const TfToken role = UsdImagingUsdToHdRole(SdfSchema::GetInstance().FindType(typeName).GetRole());

        HdPrimvarSchema::Builder builder;
        const VtValue indices = attributeValue(c, values, prim.source.AppendProperty(TfToken(property.GetString() + kIndicesSuffix)));
        if (indices.IsHolding<VtIntArray>()) {
            builder.SetIndexedPrimvarValue(HdRetainedSampledDataSource::New(value))
                .SetIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(indices.UncheckedGet<VtIntArray>()));
        } else {
            builder.SetPrimvarValue(HdRetainedSampledDataSource::New(value));
        }
        builder.SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(UsdImagingUsdToHdInterpolationToken(interpolation)));
        if (!role.IsEmpty()) {
            builder.SetRole(HdPrimvarSchema::BuildRoleDataSource(role));
        }
        int elementSize = 1;
        if (fieldAs(c, attrPath, UsdGeomTokens->elementSize, &elementSize) && elementSize > 1) {
            builder.SetElementSize(HdRetainedTypedSampledDataSource<int>::New(elementSize));
        }
        names.push_back(primvar);
        sources.push_back(builder.Build());
    }

    return HdPrimvarsSchema::BuildRetained(names.size(), names.data(), sources.data());
}

void
GeoSceneIndex::Snapshot::splitByViewportLod(const SdfPath& instancerPath,
                                            const ValuesReader& valuesOf)
{
    Prim& instancer = *prims.at(instancerPath);
    const GeoUsdConvert& c = *convert;
    const std::size_t prototypeCount = instancer.prototypes.size();

    SdfPathVector roots(prototypeCount);
    for (std::size_t k = 0; k < prototypeCount; ++k) {
        if (const Prim* root = find(instancer.prototypes[k])) {
            roots[k] = root->source;
        }
    }
    // The packed primitives of an instancer inside a prototype belong to the prototype's detail,
    // which is not the served one.
    const bool top = instancer.instancer.IsEmpty() && instancer.partition >= 0 && c.detail();
    const std::vector<std::size_t>* primitives = top ? &c.partitionPrimitives(std::size_t(instancer.partition)) : nullptr;
    VtIntArray protoIndices;
    std::vector<ViewportLodEnum> lods;
    const bool split = instanceLods(c, roots, instancer.native ? &instancer.instances : nullptr, primitives, [&]() {
        VtIntArray read;
        if (instancer.native) {
            read = instancer.protoIndices;
        } else {
            const std::shared_ptr<const GeoUsdValueMap> values = top ? valuesOf(c, std::size_t(instancer.partition)) : nullptr;
            attributeAs(c, values.get(), instancer.source.AppendProperty(UsdGeomTokens->protoIndices), &read);
        }

        return read; }, &protoIndices, &lods);
    if (!split) {
        return;
    }
    const std::size_t n = protoIndices.size();
    // Ordered by prototype then level, so which instance first asks for a stand-in does not move
    // the stand-ins' slots.
    std::set<std::pair<int, int>> standIns;
    for (std::size_t i = 0; i < n; ++i) {
        const int k = protoIndices[i];
        const bool valid = k >= 0 && std::size_t(k) < prototypeCount;
        if (valid && lods[i] != eViewportLodFull && lods[i] != eViewportLodHidden && find(instancer.prototypes[std::size_t(k)])) {
            standIns.emplace(k, int(lods[i]));
        }
    }

    std::map<std::pair<int, int>, int> slotOf;
    for (const auto& [k, level] : standIns) {
        const ViewportLodEnum lod = ViewportLodEnum(level);
        const SdfPath root = instancer.prototypes[std::size_t(k)];
        const SdfPath path = root.GetParentPath().AppendChild(TfToken(root.GetName() + "_" + viewportLodName(lod)));
        const Prim& full = *find(root);
        const Prim* parent = find(path.GetParentPath());
        auto standIn = std::make_unique<Prim>();
        standIn->source = full.source;
        standIn->type = lod == eViewportLodBox ? HdPrimTypeTokens->basisCurves : HdPrimTypeTokens->points;
        standIn->partition = full.partition >= 0 ? full.partition : instancer.partition;
        standIn->instancer = instancerPath;
        standIn->prototypeRoot = path;
        standIn->outerPrototype = full.outerPrototype;
        standIn->visible = !parent || parent->visible;
        standIn->purpose = (parent && !parent->purpose.IsEmpty()) ? parent->purpose : HdRenderTagTokens->geometry;
        standIn->lod = lod;
        standIn->lodPrototype = root;
        if (!prims.emplace(path, std::move(standIn)).second) {
            continue;
        }
        slotOf.emplace(std::make_pair(k, level), int(instancer.prototypes.size()));
        instancer.prototypes.push_back(path);
    }

    instancer.lodSlots = VtIntArray(n);
    for (std::size_t i = 0; i < n; ++i) {
        const int k = protoIndices[i];
        int slot = k;
        if (lods[i] == eViewportLodHidden) {
            slot = -1;
        } else if (lods[i] != eViewportLodFull) {
            const auto it = slotOf.find(std::make_pair(k, int(lods[i])));
            if (it != slotOf.end()) {
                slot = it->second;
            }
        }
        instancer.lodSlots[i] = slot;
    }
}

void
GeoSceneIndex::Snapshot::gatherNested(const SdfPath& instancerPath,
                                      const GfMatrix4d& toRoot,
                                      const std::function<void(const SdfPath&, const SdfPath&, const GfMatrix4d&)>& gather) const
{
    const GeoUsdConvert& c = *convert;
    const Prim& instancer = *find(instancerPath);
    VtIntArray protoIndices;
    VtMatrix4dArray transforms;
    if (instancer.native) {
        protoIndices = instancer.protoIndices;
        transforms = instanceTransforms(c, nullptr, instancer.instances);
    } else {
        VtVec3fArray positions, scales;
        VtQuathArray orientations;
        attributeAs(c, nullptr, instancer.source.AppendProperty(UsdGeomTokens->protoIndices), &protoIndices);
        attributeAs(c, nullptr, instancer.source.AppendProperty(UsdGeomTokens->positions), &positions);
        attributeAs(c, nullptr, instancer.source.AppendProperty(UsdGeomTokens->orientations), &orientations);
        attributeAs(c, nullptr, instancer.source.AppendProperty(UsdGeomTokens->scales), &scales);
        transforms = VtMatrix4dArray(protoIndices.size(), GfMatrix4d(1.0));
        // UsdGeomPointInstancer's order: scale, then orient, then translate.
        for (std::size_t i = 0; i < transforms.size(); ++i) {
            GfMatrix4d& m = transforms[i];
            if (i < scales.size()) {
                m.SetScale(GfVec3d(scales[i]));
            }
            if (i < orientations.size()) {
                m = m * GfMatrix4d(1.0).SetRotate(GfQuatd(orientations[i]));
            }
            if (i < positions.size()) {
                m.SetTranslateOnly(GfVec3d(positions[i]));
            }
        }
    }
    const GfMatrix4d instancerToRoot = instancer.world * toRoot;
    for (std::size_t i = 0; i < protoIndices.size() && i < transforms.size(); ++i) {
        const int k = protoIndices[i];
        const bool hidden = i < instancer.lodSlots.size() && instancer.lodSlots[i] < 0;
        if (hidden || k < 0 || std::size_t(k) >= instancer.prototypes.size()) {
            continue;
        }
        gather(instancer.prototypes[std::size_t(k)], instancerPath, transforms[i] * instancerToRoot);
    }
}

HdContainerDataSourceHandle
GeoSceneIndex::Snapshot::buildStandIn(const Prim& prim) const
{
    const GeoUsdConvert& c = *convert;
    // The prototype's gprims in the prototype root's space, which is where Hydra puts a prototype's
    // prims before the instance transform. An instance drawn by a stand-in no longer draws the full
    // prototype, so instancers nested in it are flattened into the stand-in too. A volume counts by
    // its grids' bounds and adds no points.
    VtVec3fArray points;
    GfVec3f lo(0.f), hi(0.f);
    bool any = false;
    auto addBound = [&](const GfVec3f& v) {
        if (any) {
            for (int k = 0; k < 3; ++k) {
                lo[k] = std::min(lo[k], v[k]);
                hi[k] = std::max(hi[k], v[k]);
            }
        } else {
            lo = hi = v;
            any = true;
        }
    };
    auto addPoint = [&](const GfVec3f& v) {
        addBound(v);
        if (prim.lod == eViewportLodPoints) {
            points.push_back(v);
        }
    };
    std::function<void(const SdfPath&, const SdfPath&, const GfMatrix4d&)> gather;
    gather = [&](const SdfPath& root, const SdfPath& instancer, const GfMatrix4d& toRoot) {
        for (auto it = prims.lower_bound(root); it != prims.end() && it->first.HasPrefix(root); ++it) {
            const Prim& p = *it->second;
            if (!p.visible || p.instancer != instancer || p.lod != eViewportLodFull) {
                continue;
            }
            if (p.type == HdPrimTypeTokens->instancer) {
                gatherNested(it->first, toRoot, gather);
                continue;
            }
            TfToken usdType;
            const GeoUsdConvert* owner = nullptr;
            std::size_t partition = 0;
            GeoBounds grids;
            if ((p.type.IsEmpty() || p.type == HdPrimTypeTokens->volume) && fieldAs(c, p.source, SdfFieldKeys->TypeName, &usdType)
                && volumePartition(c, p.source, usdType, &owner, &partition) && GeoViewerLayer::partitionBounds(*owner, partition, &grids)) {
                const GfMatrix4d m = p.world * toRoot;
                for (int i = 0; i < 8; ++i) {
                    const GfVec3d corner((i & 1) ? grids.max[0] : grids.min[0], (i & 2) ? grids.max[1] : grids.min[1], (i & 4) ? grids.max[2] : grids.min[2]);
                    addBound(GfVec3f(m.Transform(corner)));
                }
                continue;
            }
            const bool gprim = p.type == HdPrimTypeTokens->mesh || p.type == HdPrimTypeTokens->basisCurves || p.type == HdPrimTypeTokens->points;
            VtVec3fArray own;
            if (!gprim || !attributeAs(c, nullptr, p.source.AppendProperty(UsdGeomTokens->points), &own)) {
                continue;
            }
            const GfMatrix4d m = p.world * toRoot;
            const bool identity = m == GfMatrix4d(1.0);
            float longest = 0.f;
            VtValue widths;
            if (p.type != HdPrimTypeTokens->mesh) {
                // A point's or a curve's round cross-section stays round under a uniform scale and
                // grows no wider than the longest scaled axis under any other.
                longest = 1.f;
                if (!identity) {
                    longest = float(std::max({ m.GetRow3(0).GetLength(), m.GetRow3(1).GetLength(), m.GetRow3(2).GetLength() }));
                }
                widths = attributeValue(c, nullptr, p.source.AppendProperty(UsdGeomTokens->widths));
            }
            const GeoUsdPointPadding padding(widths, p.type == HdPrimTypeTokens->points, own.size());
            for (std::size_t i = 0; i < own.size(); ++i) {
                const GfVec3f at = identity ? own[i] : GfVec3f(m.Transform(GfVec3d(own[i])));
                addPoint(at);
                const float pad = longest * padding(i);
                if (pad > 0.f) {
                    addBound(at - GfVec3f(pad));
                    addBound(at + GfVec3f(pad));
                }
            }
        }
    };
    gather(prim.lodPrototype, prim.instancer, GfMatrix4d(1.0));

    TfTokenVector names;
    std::vector<HdDataSourceBaseHandle> sources;
    names.push_back(HdPrimOriginSchema::GetSchemaToken());
    sources.push_back(primOriginSource(prim.source));
    names.push_back(HdInstancedBySchema::GetSchemaToken());
    sources.push_back(instancedBySource(prim.instancer, prim.prototypeRoot));
    names.push_back(HdXformSchema::GetSchemaToken());
    sources.push_back(HdXformSchema::Builder()
                          .SetMatrix(HdRetainedTypedSampledDataSource<GfMatrix4d>::New(prim.world))
                          .SetResetXformStack(HdRetainedTypedSampledDataSource<bool>::New(true))
                          .Build());
    names.push_back(HdVisibilitySchema::GetSchemaToken());
    sources.push_back(HdVisibilitySchema::Builder().SetVisibility(HdRetainedTypedSampledDataSource<bool>::New(prim.visible)).Build());
    names.push_back(HdPurposeSchema::GetSchemaToken());
    sources.push_back(HdPurposeSchema::Builder().SetPurpose(HdRetainedTypedSampledDataSource<TfToken>::New(prim.purpose)).Build());
    names.push_back(HdExtentSchema::GetSchemaToken());
    sources.push_back(HdExtentSchema::Builder()
                          .SetMin(HdRetainedTypedSampledDataSource<GfVec3d>::New(GfVec3d(lo)))
                          .SetMax(HdRetainedTypedSampledDataSource<GfVec3d>::New(GfVec3d(hi)))
                          .Build());

    auto vertexPoints = [](const VtVec3fArray& p) {
        return HdPrimvarSchema::Builder()
            .SetPrimvarValue(HdRetainedSampledDataSource::New(VtValue(p)))
            .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->vertex))
            .SetRole(HdPrimvarSchema::BuildRoleDataSource(HdPrimvarSchemaTokens->point))
            .Build();
    };
    TfTokenVector primvarNames;
    std::vector<HdDataSourceBaseHandle> primvarSources;
    if (prim.lod == eViewportLodBox) {
        // The corners and edges UsdImaging's bounds draw mode outlines a model with.
        VtVec3fArray corners(8);
        for (std::size_t i = 0; i < 8; ++i) {
            corners[i] = GfVec3f((i & 1) ? hi[0] : lo[0], (i & 2) ? hi[1] : lo[1], (i & 4) ? hi[2] : lo[2]);
        }
        static const int edges[24] = { 0, 4, 1, 5, 2, 6, 3, 7, 0, 1, 1, 3, 3, 2, 2, 0, 4, 5, 5, 7, 7, 6, 6, 4 };
        primvarNames.push_back(HdPrimvarsSchemaTokens->points);
        primvarSources.push_back(vertexPoints(corners));
        // UsdGeomModelAPI's fallback drawModeColor.
        primvarNames.push_back(HdTokens->displayColor);
        primvarSources.push_back(HdPrimvarSchema::Builder()
                                     .SetPrimvarValue(HdRetainedSampledDataSource::New(VtValue(VtVec3fArray(1, GfVec3f(0.18f)))))
                                     .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->constant))
                                     .SetRole(HdPrimvarSchema::BuildRoleDataSource(HdPrimvarSchemaTokens->color))
                                     .Build());
        names.push_back(HdPrimvarsSchema::GetSchemaToken());
        sources.push_back(HdPrimvarsSchema::BuildRetained(primvarNames.size(), primvarNames.data(), primvarSources.data()));
        names.push_back(HdBasisCurvesSchema::GetSchemaToken());
        sources.push_back(HdBasisCurvesSchema::Builder()
                              .SetTopology(HdBasisCurvesTopologySchema::Builder()
                                               .SetCurveVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New(VtIntArray(12, 2)))
                                               .SetCurveIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(VtIntArray(std::begin(edges), std::end(edges))))
                                               .SetBasis(HdRetainedTypedSampledDataSource<TfToken>::New(UsdGeomTokens->bezier))
                                               .SetType(HdRetainedTypedSampledDataSource<TfToken>::New(UsdGeomTokens->linear))
                                               .SetWrap(HdRetainedTypedSampledDataSource<TfToken>::New(UsdGeomTokens->nonperiodic))
                                               .Build())
                              .Build());

        return HdRetainedContainerDataSource::New(names.size(), names.data(), sources.data());
    }

    if (prim.lod == eViewportLodCentroid) {
        points = VtVec3fArray(1, (lo + hi) * 0.5f);
    }
    primvarNames.push_back(HdPrimvarsSchemaTokens->points);
    primvarSources.push_back(vertexPoints(points));
    primvarNames.push_back(HdPrimvarsSchemaTokens->widths);
    primvarSources.push_back(HdPrimvarSchema::Builder()
                                 .SetPrimvarValue(HdRetainedSampledDataSource::New(VtValue(VtFloatArray(1, float(c.options().defaultPointWidth)))))
                                 .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->constant))
                                 .Build());
    names.push_back(HdPrimvarsSchema::GetSchemaToken());
    sources.push_back(HdPrimvarsSchema::BuildRetained(primvarNames.size(), primvarNames.data(), primvarSources.data()));

    return HdRetainedContainerDataSource::New(names.size(), names.data(), sources.data());
}

HdContainerDataSourceHandle
GeoSceneIndex::Snapshot::buildVolumeField(const Prim& prim) const
{
    const GeoUsdConvert& c = *convert;
    // A prototype's values belong to the prototype's own convert, which field() reaches.
    const std::shared_ptr<const GeoUsdValueMap> values = prim.instancer.IsEmpty() ? c.partitionValues(std::size_t(prim.partition)) : nullptr;
    TfTokenVector names;
    std::vector<HdDataSourceBaseHandle> sources;
    names.push_back(HdVolumeFieldSchemaTokens->filePath);
    sources.push_back(HdRetainedTypedSampledDataSource<SdfAssetPath>::New(prim.fieldFile));
    // UsdImaging serves every OpenVDBAsset attribute under volumeField, fieldClass included.
    for (const TfToken& property : prim.properties) {
        if (property == UsdVolTokens->filePath) {
            continue;
        }
        const VtValue value = attributeValue(c, values.get(), prim.source.AppendProperty(property));
        if (value.IsHolding<TfToken>()) {
            names.push_back(property);
            sources.push_back(HdRetainedTypedSampledDataSource<TfToken>::New(value.UncheckedGet<TfToken>()));
        } else if (value.IsHolding<int>()) {
            names.push_back(property);
            sources.push_back(HdRetainedTypedSampledDataSource<int>::New(value.UncheckedGet<int>()));
        }
    }

    return HdRetainedContainerDataSource::New(names.size(), names.data(), sources.data());
}

bool
GeoSceneIndex::Snapshot::previewMoves(const Prim& prim)
{
    return !prim.source.IsEmpty() && prim.instancer.IsEmpty() && (prim.lod == eViewportLodFull) && !prim.type.IsEmpty()
        && (prim.type != openvdbAssetType()) && (prim.type != HdPrimTypeTokens->geomSubset);
}

HdContainerDataSourceHandle
GeoSceneIndex::Snapshot::build(const Prim& prim) const
{
    if (prim.source.IsEmpty()) {
        return HdRetainedContainerDataSource::New();
    }
    if (prim.lod != eViewportLodFull) {
        return buildStandIn(prim);
    }
    const GeoUsdConvert& c = *convert;
    TfTokenVector names;
    std::vector<HdDataSourceBaseHandle> sources;
    names.push_back(HdPrimOriginSchema::GetSchemaToken());
    sources.push_back(primOriginSource(prim.source));
    if (!prim.instancer.IsEmpty()) {
        names.push_back(HdInstancedBySchema::GetSchemaToken());
        sources.push_back(instancedBySource(prim.instancer, prim.prototypeRoot));
    }
    if (prim.type == openvdbAssetType()) {
        names.push_back(HdVolumeFieldSchema::GetSchemaToken());
        sources.push_back(buildVolumeField(prim));

        return HdRetainedContainerDataSource::New(names.size(), names.data(), sources.data());
    }
    if (prim.type == HdPrimTypeTokens->geomSubset) {
        TfToken elementType = UsdGeomTokens->face;
        VtIntArray indices;
        attributeAs(c, nullptr, prim.source.AppendProperty(UsdGeomTokens->elementType), &elementType);
        attributeAs(c, nullptr, prim.source.AppendProperty(UsdGeomTokens->indices), &indices);
        const TfToken subsetType = elementType == UsdGeomTokens->point ? HdGeomSubsetSchemaTokens->typePointSet : HdGeomSubsetSchemaTokens->typeFaceSet;
        names.push_back(HdGeomSubsetSchema::GetSchemaToken());
        sources.push_back(HdGeomSubsetSchema::Builder()
                              .SetType(HdGeomSubsetSchema::BuildTypeDataSource(subsetType))
                              .SetIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(indices))
                              .Build());

        return HdRetainedContainerDataSource::New(names.size(), names.data(), sources.data());
    }

    names.push_back(HdXformSchema::GetSchemaToken());
    sources.push_back(HdXformSchema::Builder()
                          .SetMatrix(HdRetainedTypedSampledDataSource<GfMatrix4d>::New(prim.world))
                          .SetResetXformStack(HdRetainedTypedSampledDataSource<bool>::New(true))
                          .Build());
    names.push_back(HdVisibilitySchema::GetSchemaToken());
    sources.push_back(HdVisibilitySchema::Builder().SetVisibility(HdRetainedTypedSampledDataSource<bool>::New(prim.visible)).Build());
    names.push_back(HdPurposeSchema::GetSchemaToken());
    sources.push_back(HdPurposeSchema::Builder().SetPurpose(HdRetainedTypedSampledDataSource<TfToken>::New(prim.purpose)).Build());
    if (prim.type.IsEmpty()) {
        return HdRetainedContainerDataSource::New(names.size(), names.data(), sources.data());
    }

    // The data sources share the convert's arrays by VtArray refcount, so the map can go after this.
    // A prototype's values belong to the prototype's own convert, which field() reaches.
    const std::shared_ptr<const GeoUsdValueMap> values = prim.instancer.IsEmpty() ? c.partitionValues(std::size_t(prim.partition)) : nullptr;
    const GeoUsdValueMap* v = values.get();
    auto path = [&](const TfToken& property) {
        return prim.source.AppendProperty(property);
    };

    if (prim.type == HdPrimTypeTokens->instancer) {
        VtIntArray protoIndices;
        names.push_back(HdPrimvarsSchema::GetSchemaToken());
        if (prim.native) {
            protoIndices = prim.protoIndices;
            const HdDataSourceBaseHandle transforms = HdPrimvarSchema::Builder()
                                                          .SetPrimvarValue(HdRetainedSampledDataSource::New(VtValue(instanceTransforms(c, v, prim.instances))))
                                                          .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->instance))
                                                          .Build();
            sources.push_back(HdPrimvarsSchema::BuildRetained(1, &HdInstancerTokens->instanceTransforms, &transforms));
        } else {
            attributeAs(c, v, path(UsdGeomTokens->protoIndices), &protoIndices);
            sources.push_back(buildInstancePrimvars(prim, v));
        }
        names.push_back(HdInstancerTopologySchema::GetSchemaToken());
        sources.push_back(buildInstancerTopology(prim, protoIndices));

        return HdRetainedContainerDataSource::New(names.size(), names.data(), sources.data());
    }

    VtVec3fArray extent;
    if (attributeAs(c, v, path(UsdGeomTokens->extent), &extent) && extent.size() == 2) {
        names.push_back(HdExtentSchema::GetSchemaToken());
        sources.push_back(HdExtentSchema::Builder()
                              .SetMin(HdRetainedTypedSampledDataSource<GfVec3d>::New(GfVec3d(extent[0])))
                              .SetMax(HdRetainedTypedSampledDataSource<GfVec3d>::New(GfVec3d(extent[1])))
                              .Build());
    }
    if (prim.type == HdPrimTypeTokens->volume) {
        TfTokenVector fieldNames;
        std::vector<HdDataSourceBaseHandle> fieldPaths;
        for (const std::pair<TfToken, SdfPath>& field : prim.fieldBinding) {
            fieldNames.push_back(field.first);
            fieldPaths.push_back(HdRetainedTypedSampledDataSource<SdfPath>::New(field.second));
        }
        names.push_back(HdVolumeFieldBindingSchema::GetSchemaToken());
        sources.push_back(HdVolumeFieldBindingSchema::BuildRetained(fieldNames.size(), fieldNames.data(), fieldPaths.data()));

        return HdRetainedContainerDataSource::New(names.size(), names.data(), sources.data());
    }
    names.push_back(HdPrimvarsSchema::GetSchemaToken());
    sources.push_back(buildPrimvars(prim, v));

    if (prim.type == HdPrimTypeTokens->mesh) {
        VtIntArray counts, indices, holes;
        TfToken orientation = UsdGeomTokens->rightHanded, scheme = UsdGeomTokens->catmullClark;
        bool doubleSided = false;
        attributeAs(c, v, path(UsdGeomTokens->faceVertexCounts), &counts);
        attributeAs(c, v, path(UsdGeomTokens->faceVertexIndices), &indices);
        attributeAs(c, v, path(UsdGeomTokens->holeIndices), &holes);
        attributeAs(c, v, path(UsdGeomTokens->orientation), &orientation);
        attributeAs(c, v, path(UsdGeomTokens->subdivisionScheme), &scheme);
        attributeAs(c, v, path(UsdGeomTokens->doubleSided), &doubleSided);
        names.push_back(HdMeshSchema::GetSchemaToken());
        sources.push_back(HdMeshSchema::Builder()
                              .SetTopology(HdMeshTopologySchema::Builder()
                                               .SetFaceVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New(counts))
                                               .SetFaceVertexIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(indices))
                                               .SetHoleIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(holes))
                                               .SetOrientation(HdMeshTopologySchema::BuildOrientationDataSource(orientation))
                                               .Build())
                              .SetSubdivisionScheme(HdRetainedTypedSampledDataSource<TfToken>::New(scheme))
                              .SetDoubleSided(HdRetainedTypedSampledDataSource<bool>::New(doubleSided))
                              .Build());
    } else if (prim.type == HdPrimTypeTokens->basisCurves) {
        VtIntArray counts;
        TfToken basis = UsdGeomTokens->bezier, type = UsdGeomTokens->cubic, wrap = UsdGeomTokens->nonperiodic;
        attributeAs(c, v, path(UsdGeomTokens->curveVertexCounts), &counts);
        attributeAs(c, v, path(UsdGeomTokens->basis), &basis);
        attributeAs(c, v, path(UsdGeomTokens->type), &type);
        attributeAs(c, v, path(UsdGeomTokens->wrap), &wrap);
        names.push_back(HdBasisCurvesSchema::GetSchemaToken());
        sources.push_back(HdBasisCurvesSchema::Builder()
                              .SetTopology(HdBasisCurvesTopologySchema::Builder()
                                               .SetCurveVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New(counts))
                                               .SetBasis(HdRetainedTypedSampledDataSource<TfToken>::New(basis))
                                               .SetType(HdRetainedTypedSampledDataSource<TfToken>::New(type))
                                               .SetWrap(HdRetainedTypedSampledDataSource<TfToken>::New(wrap))
                                               .Build())
                              .Build());
    }

    return HdRetainedContainerDataSource::New(names.size(), names.data(), sources.data());
}

GeoSceneIndexRefPtr
GeoSceneIndex::New(const SdfPath& prefix)
{
    return TfCreateRefPtr(new GeoSceneIndex(prefix));
}

GeoSceneIndex::GeoSceneIndex(const SdfPath& prefix)
    : _prefix(prefix.IsEmpty() ? SdfPath::AbsoluteRootPath() : prefix)
    , _overlay(HdRetainedSceneIndex::New())
{
    auto empty = std::make_shared<Snapshot>();
    empty->prims.emplace(SdfPath::AbsoluteRootPath(), std::make_unique<Prim>());
    _snapshot = empty;
}

GeoSceneIndex::~GeoSceneIndex() = default;

namespace {

thread_local GeoSceneIndex::Arming* tArmedGeo = nullptr;

} // namespace

GeoSceneIndex::Arming::Arming(const GeoSceneIndexRefPtr& sceneIndex)
    : _previous(tArmedGeo)
    , _sceneIndex(sceneIndex)
{
    tArmedGeo = this;
}

GeoSceneIndex::Arming::~Arming()
{
    tArmedGeo = _previous;
}

GeoSceneIndexRefPtr
GeoSceneIndex::Arming::current()
{
    return tArmedGeo ? tArmedGeo->_sceneIndex : GeoSceneIndexRefPtr();
}

std::shared_ptr<const GeoSceneIndex::Snapshot>
GeoSceneIndex::snapshot() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _snapshot;
}

std::shared_ptr<const void>
GeoSceneIndex::servedPrims() const
{
    return snapshot();
}

void
GeoSceneIndex::served(std::shared_ptr<const Snapshot>* snapshot,
                      std::shared_ptr<const Bindings>* bindings,
                      std::shared_ptr<const GfMatrix4d>* preview) const
{
    std::lock_guard<std::mutex> lock(_mutex);

    *snapshot = _snapshot;
    *bindings = _bindings;
    if (preview) {
        *preview = _preview;
    }
}

std::shared_ptr<const GeoSceneIndex::Bindings>
GeoSceneIndex::resolveBindings(const Snapshot& snapshot,
                               const GeoMaterialAssignment* assignment) const
{
    if (!assignment || !snapshot.convert || !SdfPath::IsValidPathString(assignment->material)) {
        return nullptr;
    }
    const SdfPath material(assignment->material);
    if (!material.IsAbsolutePath() || !material.IsPrimPath()) {
        return nullptr;
    }
    const GeoUsdConvert& c = *snapshot.convert;
    auto bindings = std::make_shared<Bindings>();
    bindings->material = material;
    const HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder().SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(material)).Build();
    const TfToken purposes[] = { HdMaterialBindingsSchemaTokens->allPurpose, HdTokens->preview };
    const HdDataSourceBaseHandle values[] = { binding, binding };
    bindings->bindings = HdMaterialBindingsSchema::BuildRetained(2, purposes, values);
    bindings->bound = HdRetainedContainerDataSource::New(HdMaterialBindingsSchema::GetSchemaToken(), bindings->bindings);

    // Only a mesh served from its own partition: a prototype's prims belong to the prototype's
    // convert, and a stand-in draws no faces of its own.
    const auto meshAt = [&](const std::string& convertPath, SdfPath* path) -> const Prim* {
        if (!SdfPath::IsValidPathString(convertPath)) {
            return nullptr;
        }
        const SdfPath source(convertPath);
        if (!source.IsAbsolutePath() || !source.IsPrimPath()) {
            return nullptr;
        }
        *path = indexPath(source);
        const Prim* prim = snapshot.find(*path);
        if (!prim || (prim->type != HdPrimTypeTokens->mesh) || (prim->partition < 0) || !prim->instancer.IsEmpty() || (prim->lod != eViewportLodFull)
            || (c.partitionKind(std::size_t(prim->partition)) != eGeoUsdPrimMesh)) {
            return nullptr;
        }

        return prim;
    };
    for (const std::string& mesh : assignment->meshes) {
        SdfPath path;
        if (meshAt(mesh, &path)) {
            bindings->meshes.insert(path);
        }
    }
    if (SdfPath::IsValidIdentifier(assignment->subsetName)) {
        bindings->subsetName = TfToken(assignment->subsetName);
        for (const GeoMaterialAssignment::Subset& subset : assignment->subsets) {
            SdfPath meshPath;
            const Prim* mesh = meshAt(subset.mesh, &meshPath);
            if (!mesh || subset.faces.empty()) {
                continue;
            }
            const std::size_t faceCount = c.partitionPrimitives(std::size_t(mesh->partition)).size();
            VtIntArray faces;
            faces.reserve(subset.faces.size());
            bool within = true;
            for (int face : subset.faces) {
                within = within && (face >= 0) && (std::size_t(face) < faceCount);
                faces.push_back(face);
            }
            const SdfPath path = meshPath.AppendChild(bindings->subsetName);
            // A prim the convert serves at that path keeps it.
            if (!within || snapshot.find(path)) {
                continue;
            }
            const TfToken names[] = { HdPrimOriginSchema::GetSchemaToken(), HdGeomSubsetSchema::GetSchemaToken(), HdMaterialBindingsSchema::GetSchemaToken() };
            const HdDataSourceBaseHandle sources[] = { primOriginSource(mesh->source.AppendChild(bindings->subsetName)),
                                                       HdGeomSubsetSchema::Builder()
                                                           .SetType(HdGeomSubsetSchema::BuildTypeDataSource(HdGeomSubsetSchemaTokens->typeFaceSet))
                                                           .SetIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(faces))
                                                           .Build(),
                                                       bindings->bindings };
            Bindings::Subset& entry = bindings->subsets[path];
            entry.faces = faces;
            entry.dataSource = HdRetainedContainerDataSource::New(3, names, sources);
        }
    }
    if (bindings->meshes.empty() && bindings->subsets.empty()) {
        return nullptr;
    }

    return bindings;
} // GeoSceneIndex::resolveBindings

void
GeoSceneIndex::setMaterialBindings(std::shared_ptr<const GeoMaterialAssignment> assignment)
{
    std::shared_ptr<const Snapshot> current;
    std::shared_ptr<const Bindings> before;
    served(&current, &before);
    const std::shared_ptr<const Bindings> after = resolveBindings(*current, assignment.get());
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _assignment = std::move(assignment);
        _bindings = after;
    }
    if (!_IsObserved() || (!before && !after)) {
        return;
    }
    HdSceneIndexObserver::RemovedPrimEntries removed;
    HdSceneIndexObserver::AddedPrimEntries added;
    HdSceneIndexObserver::DirtiedPrimEntries dirtied;
    const auto never = [](const SdfPath&) { return false; };
    Bindings::diff(before.get(), after.get(), never, never, &removed, &added, &dirtied);
    if (!removed.empty()) {
        _SendPrimsRemoved(removed);
    }
    if (!added.empty()) {
        _SendPrimsAdded(added);
    }
    if (!dirtied.empty()) {
        _SendPrimsDirtied(dirtied);
    }
}

std::shared_ptr<const GeoMaterialAssignment>
GeoSceneIndex::materialBindings() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _assignment;
}

void
GeoSceneIndex::setPreviewTransform(const GfMatrix4d& delta)
{
    servePreview(std::make_shared<const GfMatrix4d>(delta));
}

void
GeoSceneIndex::clearPreviewTransform()
{
    servePreview(nullptr);
}

bool
GeoSceneIndex::hasPreviewTransform() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _preview != nullptr;
}

GfMatrix4d
GeoSceneIndex::previewTransform() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _preview ? *_preview : GfMatrix4d(1.0);
}

void
GeoSceneIndex::servePreview(std::shared_ptr<const GfMatrix4d> preview)
{
    std::shared_ptr<const Snapshot> current;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        const bool same = preview ? (_preview && (*_preview == *preview)) : !_preview;
        if (same) {
            return;
        }
        _preview = std::move(preview);
        current = _snapshot;
    }
    if (!_IsObserved()) {
        return;
    }
    HdSceneIndexObserver::DirtiedPrimEntries dirtied;
    const HdDataSourceLocatorSet xform { HdXformSchema::GetDefaultLocator() };
    for (const auto& entry : current->prims) {
        if (Snapshot::previewMoves(*entry.second)) {
            dirtied.emplace_back(entry.first, xform);
        }
    }
    if (dirtied.empty()) {
        return;
    }
    _dirtyXform += dirtied.size();
    _SendPrimsDirtied(dirtied);
}

std::shared_ptr<const GeoUsdConvert>
GeoSceneIndex::convert() const
{
    return snapshot()->convert;
}

SdfPath
GeoSceneIndex::indexPath(const SdfPath& convertPath) const
{
    return convertPath.ReplacePrefix(SdfPath::AbsoluteRootPath(), _prefix);
}

HdContainerDataSourceHandle
GeoSceneIndex::primOriginSource(const SdfPath& convertPath)
{
    return HdRetainedContainerDataSource::New(
        HdPrimOriginSchemaTokens->scenePath,
        HdRetainedTypedSampledDataSource<HdPrimOriginSchema::OriginPath>::New(HdPrimOriginSchema::OriginPath(convertPath)));
}

GfMatrix4d
GeoSceneIndex::convertWorld(const GeoUsdConvert& convert,
                            const SdfPath& convertPath)
{
    GfMatrix4d world(1.0);
    for (SdfPath at = convertPath.GetPrimPath(); at.IsPrimPath(); at = at.GetParentPath()) {
        bool resets = false;
        world = world * localTransform(convert, at, &resets);
        if (resets) {
            break;
        }
    }

    return world;
}

std::vector<GeoSceneIndex::ViewportLodEnum>
GeoSceneIndex::instanceViewportLods(const GeoUsdConvert& convert,
                                    std::size_t partition)
{
    const SdfPath& path = convert.partitionPath(partition);
    NativeInstancing native;
    SdfPathVector roots;
    const bool isNative = convert.partitionKind(partition) == eGeoUsdPrimNativeInstances;
    if (isNative) {
        if (!nativeInstancing(convert, path, &native)) {
            return {};
        }
        roots = native.prototypes;
    } else {
        SdfPathListOp targets;
        if (!fieldAs(convert, path.AppendProperty(UsdGeomTokens->prototypes), SdfFieldKeys->TargetPaths, &targets)) {
            return {};
        }
        roots = targets.GetExplicitItems();
    }
    for (SdfPath& root : roots) {
        if (!convert.hasSpec(root)) {
            root = SdfPath();
        }
    }
    VtIntArray protoIndices;
    std::vector<ViewportLodEnum> lods;
    const bool split = instanceLods(convert, roots, isNative ? &native.instances : nullptr, convert.detail() ? &convert.partitionPrimitives(partition) : nullptr, [&]() {
        VtIntArray read;
        if (isNative) {
            read = native.protoIndices;
        } else {
            attributeAs(convert, convert.partitionValues(partition).get(), path.AppendProperty(UsdGeomTokens->protoIndices), &read);
        }

        return read; }, &protoIndices, &lods);
    if (!split) {
        return {};
    }
    // Snapshot::splitByViewportLod makes no stand-in for a prototype without a root prim.
    bool any = false;
    for (std::size_t i = 0; i < lods.size(); ++i) {
        const int k = protoIndices[i];
        if (lods[i] != eViewportLodHidden && k >= 0 && std::size_t(k) < roots.size() && roots[std::size_t(k)].IsEmpty()) {
            lods[i] = eViewportLodFull;
        }
        any = any || lods[i] != eViewportLodFull;
    }
    if (!any) {
        lods.clear();
    }

    return lods;
} // GeoSceneIndex::instanceViewportLods

HdSceneIndexPrim
GeoSceneIndex::GetPrim(const SdfPath& primPath) const
{
    std::shared_ptr<const Snapshot> s;
    std::shared_ptr<const Bindings> b;
    std::shared_ptr<const GfMatrix4d> preview;
    served(&s, &b, &preview);
    const Prim* prim = s->find(primPath);
    if (!prim) {
        const Bindings::Subset* subset = b ? b->findSubset(primPath) : nullptr;

        return subset ? HdSceneIndexPrim { HdPrimTypeTokens->geomSubset, subset->dataSource } : HdSceneIndexPrim();
    }
    if (primPath.IsAbsoluteRootPath()) {
        return HdSceneIndexPrim();
    }
    std::call_once(prim->built, [&] {
        prim->dataSource = s->build(*prim);
    });
    HdContainerDataSourceHandle source = prim->dataSource;
    if (b && b->meshes.count(primPath)) {
        source = HdOverlayContainerDataSource::New(b->bound, source);
    }
    if (preview && Snapshot::previewMoves(*prim)) {
        const HdContainerDataSourceHandle moved = HdXformSchema::Builder()
                                                      .SetMatrix(HdRetainedTypedSampledDataSource<GfMatrix4d>::New(prim->world * *preview))
                                                      .SetResetXformStack(HdRetainedTypedSampledDataSource<bool>::New(true))
                                                      .Build();
        source = HdOverlayContainerDataSource::New(HdRetainedContainerDataSource::New(HdXformSchema::GetSchemaToken(), moved), source);
    }

    return HdSceneIndexPrim { prim->type, source };
}

SdfPathVector
GeoSceneIndex::GetChildPrimPaths(const SdfPath& primPath) const
{
    std::shared_ptr<const Snapshot> s;
    std::shared_ptr<const Bindings> b;
    served(&s, &b);
    const Prim* prim = s->find(primPath);
    if (!prim) {
        return SdfPathVector();
    }
    if (b && !b->subsets.empty() && (prim->type == HdPrimTypeTokens->mesh)) {
        const SdfPath subset = primPath.AppendChild(b->subsetName);
        if (b->findSubset(subset)) {
            SdfPathVector children = prim->children;
            children.push_back(subset);

            return children;
        }
    }

    return prim->children;
}

SdfPathVector
GeoSceneIndex::volumePaths() const
{
    const std::shared_ptr<const Snapshot> s = snapshot();
    SdfPathVector paths;
    for (const auto& entry : s->prims) {
        if (entry.second->type == HdPrimTypeTokens->volume) {
            paths.push_back(entry.first);
        }
    }

    return paths;
}

GeoSceneIndex::DirtyCounts
GeoSceneIndex::classifyDirties(const HdSceneIndexObserver::DirtiedPrimEntries& dirtied)
{
    DirtyCounts kinds;
    const HdDataSourceLocator points = HdPrimvarsSchema::GetPointsLocator();
    const HdDataSourceLocator extent = HdExtentSchema::GetDefaultLocator();
    const HdDataSourceLocator xformLocator = HdXformSchema::GetDefaultLocator();
    const HdDataSourceLocator meshTopology = HdMeshSchema::GetTopologyLocator();
    const HdDataSourceLocator curvesTopology = HdBasisCurvesSchema::GetTopologyLocator();
    for (const HdSceneIndexObserver::DirtiedPrimEntry& entry : dirtied) {
        bool hasPoints = false, hasExtent = false, hasXform = false, hasTopology = false;
        std::size_t count = 0;
        for (const HdDataSourceLocator& l : entry.dirtyLocators) {
            ++count;
            hasPoints = hasPoints || l == points;
            hasExtent = hasExtent || l == extent;
            hasXform = hasXform || l == xformLocator;
            hasTopology = hasTopology || l == meshTopology || l == curvesTopology;
        }
        if (hasTopology) {
            ++kinds.topology;
        } else if (hasPoints && count == 1) {
            ++kinds.pointsOnly;
        } else if (hasPoints && hasExtent && count == 2) {
            ++kinds.pointsAndExtent;
        } else if (hasXform && count == 1) {
            ++kinds.xform;
        } else {
            ++kinds.other;
        }
    }

    return kinds;
}

std::shared_ptr<const GeoSceneIndex::Prepared>
GeoSceneIndex::prepare(std::shared_ptr<GeoUsdConvert> next) const
{
    return prepareFrom(std::move(next), true, true);
}

std::shared_ptr<const GeoSceneIndex::Prepared>
GeoSceneIndex::prepareFrom(std::shared_ptr<GeoUsdConvert> next,
                           bool adopt,
                           bool diffDirties) const
{
    auto prepared = std::make_shared<Prepared>();
    if (next && next->options().inputScene) {
        TF_CODING_ERROR("GeoSceneIndex cannot serve a convert authored over an input scene");
        next.reset();
    }
    const std::shared_ptr<const Snapshot> before = snapshot();
    prepared->base = before;
    prepared->convert = next;
    if (next == before->convert) {
        return prepared;
    }
    prepared->empty = false;
    // Partition signatures hash the detail only, so they say nothing across differing options.
    const bool sameSource = next && before->convert && sameOptions(next->options(), before->convert->options());
    if (sameSource && adopt) {
        const PhaseTimer adoptTimer(_timing, "geoAdopt");
        next->adoptUnchangedPartitions(*before->convert);
    }

    double valuesMs = 0.;
    const ValuesReader valuesOf = [&](const GeoUsdConvert& c, std::size_t partition) -> std::shared_ptr<const GeoUsdValueMap> {
        if (!_timing) {
            return c.partitionValues(partition);
        }
        const TimingClock::time_point start = TimingClock::now();
        std::shared_ptr<const GeoUsdValueMap> values = c.partitionValues(partition);
        valuesMs += millisecondsSince(start);

        return values;
    };
    PhaseTimer snapshotTimer(_timing, "geoSnapshot");
    auto after = std::make_shared<Snapshot>();
    after->convert = next;
    after->prims.emplace(SdfPath::AbsoluteRootPath(), std::make_unique<Prim>());
    if (next) {
        const GeoUsdConvert& c = *next;
        // Served prims and the ancestors they need, by convert path.
        std::set<SdfPath> kept;
        // UsdImaging draws native instances through an instancer it synthesises over the
        // prototypes under the class, so the instancing prim becomes that instancer here.
        std::map<SdfPath, NativeInstancing> natives;
        FieldFiles fieldFiles;
        c.visitSpecs([&](const SdfPath& path) {
            if (!path.IsPrimPath()) {
                return true;
            }
            const int partition = c.specPartition(path);
            if (partition >= 0 && servedKind(c.partitionKind(std::size_t(partition)))) {
                TfToken usdType;
                fieldAs(c, path, SdfFieldKeys->TypeName, &usdType);
                const TfToken type = servedType(c, path, usdType, valuesOf, &fieldFiles);
                NativeInstancing native;
                if (hydraType(usdType).IsEmpty() && nativeInstancing(c, path, &native)) {
                    natives.emplace(path, std::move(native));
                }
                if (!type.IsEmpty() || natives.count(path) || isosurfaceInPrototype(c, path, usdType)) {
                    for (SdfPath p = path; p.IsPrimPath() && kept.insert(p).second; p = p.GetParentPath()) {
                    }
                }
            }

            return true;
        });
        if (!kept.empty()) {
            for (SdfPath p = _prefix; p.IsPrimPath(); p = p.GetParentPath()) {
                after->prims.emplace(p, std::make_unique<Prim>());
            }
        }
        SdfPathVector instancers;
        // std::set order puts every parent before its children.
        for (const SdfPath& source : kept) {
            auto prim = std::make_unique<Prim>();
            prim->source = source;
            const int partition = c.specPartition(source);
            TfToken usdType;
            fieldAs(c, source, SdfFieldKeys->TypeName, &usdType);
            if (partition >= 0 && servedKind(c.partitionKind(std::size_t(partition)))) {
                prim->type = servedType(c, source, usdType, valuesOf, &fieldFiles);
                prim->partition = partition;
            }
            if (prim->type == openvdbAssetType()) {
                prim->fieldFile = fieldFiles.at(source);
            }
            fieldAs(c, source, SdfChildrenKeys->PropertyChildren, &prim->properties);
            if (prim->type == HdPrimTypeTokens->volume) {
                for (const TfToken& property : prim->properties) {
                    SdfPathListOp targets;
                    if (!TfStringStartsWith(property.GetString(), kFieldPrefix) || !fieldAs(c, source.AppendProperty(property), SdfFieldKeys->TargetPaths, &targets)) {
                        continue;
                    }
                    const SdfPathVector& items = targets.GetExplicitItems();
                    if (items.size() == 1 && kept.count(items.front())) {
                        prim->fieldBinding.emplace_back(TfToken(property.GetString().substr(kFieldPrefix.size())), indexPath(items.front()));
                    }
                }
            }

            const SdfPath path = indexPath(source);
            const auto native = natives.find(source);
            if (native != natives.end()) {
                prim->type = HdPrimTypeTokens->instancer;
                prim->native = true;
                for (const SdfPath& root : native->second.prototypes) {
                    prim->prototypes.push_back(indexPath(root));
                }
                prim->instances = std::move(native->second.instances);
                prim->protoIndices = native->second.protoIndices;
            } else if (prim->type == HdPrimTypeTokens->instancer) {
                SdfPathListOp targets;
                if (fieldAs(c, source.AppendProperty(UsdGeomTokens->prototypes), SdfFieldKeys->TargetPaths, &targets)) {
                    for (const SdfPath& target : targets.GetExplicitItems()) {
                        prim->prototypes.push_back(indexPath(target));
                    }
                }
            }
            const Prim* parent = after->find(path.GetParentPath());
            const Prim* grandparent = parent ? after->find(path.GetParentPath().GetParentPath()) : nullptr;
            const bool isPrototypeRoot = grandparent && grandparent->type == HdPrimTypeTokens->instancer && std::find(grandparent->prototypes.begin(), grandparent->prototypes.end(), path) != grandparent->prototypes.end();
            if (isPrototypeRoot) {
                prim->instancer = path.GetParentPath().GetParentPath();
                prim->prototypeRoot = path;
                prim->outerPrototype = grandparent->instancer.IsEmpty() ? source : grandparent->outerPrototype;
            } else if (parent) {
                prim->instancer = parent->instancer;
                prim->prototypeRoot = parent->prototypeRoot;
                prim->outerPrototype = parent->outerPrototype;
            }
            bool resets = false;
            const GfMatrix4d local = localTransform(c, source, &resets);
            // Hydra places a prototype by the instance and instancer transforms, so the
            // instancer's own ancestors must not reach it a second time.
            prim->world = (resets || !parent || isPrototypeRoot) ? local : local * parent->world;
            TfToken visibility;
            prim->visible = (!parent || parent->visible) && !(attributeAs(c, nullptr, source.AppendProperty(UsdGeomTokens->visibility), &visibility) && visibility == UsdGeomTokens->invisible);
            TfToken purpose;
            if (attributeAs(c, nullptr, source.AppendProperty(UsdGeomTokens->purpose), &purpose) && !purpose.IsEmpty()) {
                // Hydra names the default purpose after its render tag.
                prim->purpose = purpose == UsdGeomTokens->default_ ? HdRenderTagTokens->geometry : purpose;
            } else {
                prim->purpose = (parent && !parent->purpose.IsEmpty()) ? parent->purpose : HdRenderTagTokens->geometry;
            }
            if (prim->type == HdPrimTypeTokens->instancer) {
                instancers.push_back(path);
            }
            after->prims.emplace(path, std::move(prim));
        }
        // Prototype roots follow their instancer in the walk above, so the split waits for them.
        for (const SdfPath& path : instancers) {
            after->splitByViewportLod(path, valuesOf);
        }
        for (auto& entry : after->prims) {
            if (!entry.first.IsAbsoluteRootPath()) {
                after->prims.at(entry.first.GetParentPath())->children.push_back(entry.first);
            }
        }
    }

    snapshotTimer.stop(valuesMs);

    HdSceneIndexObserver::RemovedPrimEntries& removed = prepared->removed;
    HdSceneIndexObserver::AddedPrimEntries& added = prepared->added;
    HdSceneIndexObserver::DirtiedPrimEntries& dirtied = prepared->dirtied;
    // Diffed even with no observer, so that the counts include the prims a later observer finds
    // by traversal; dirtied locators matter to observers only.
    {
        PhaseTimer compareTimer(_timing, "geoCompare");
        const double snapshotValuesMs = valuesMs;
        auto retyped = [&](const Prim& a, const Prim& b) {
            return a.type != b.type || (a.partition >= 0) != (b.partition >= 0) || a.source.IsEmpty() != b.source.IsEmpty() || a.instancer != b.instancer || a.prototypeRoot != b.prototypeRoot || a.native != b.native;
        };
        std::map<std::size_t, std::map<SdfPath, U64>> beforeHashes, afterHashes;
        auto prototypeHash = [&](std::map<std::size_t, std::map<SdfPath, U64>>& cache, const GeoUsdConvert& c, std::size_t partition, const SdfPath& root) {
            auto it = cache.find(partition);
            if (it == cache.end()) {
                it = cache.emplace(partition, prototypeHashes(c, partition, valuesOf)).first;
            }
            const auto h = it->second.find(root);

            return h == it->second.end() ? U64(0) : h->second;
        };
        // Hydra drops the whole subtree under a removed prim, so its survivors are added again.
        SdfPath removedRoot;
        for (const auto& entry : before->prims) {
            const SdfPath& path = entry.first;
            if (path.IsAbsoluteRootPath() || (!removedRoot.IsEmpty() && path.HasPrefix(removedRoot))) {
                continue;
            }
            const Prim* b = after->find(path);
            if (!b || retyped(*entry.second, *b)) {
                removed.emplace_back(path);
                removedRoot = path;
            }
        }
        auto underRemoved = [&](const SdfPath& path) {
            const auto it = std::upper_bound(removed.begin(), removed.end(), path, [](const SdfPath& p, const HdSceneIndexObserver::RemovedPrimEntry& e) {
                return p < e.primPath;
            });

            return it != removed.begin() && path.HasPrefix(std::prev(it)->primPath);
        };
        for (const auto& entry : after->prims) {
            const SdfPath& path = entry.first;
            if (path.IsAbsoluteRootPath()) {
                continue;
            }
            const Prim& b = *entry.second;
            const Prim* a = before->find(path);
            if (!a || underRemoved(path)) {
                added.emplace_back(path, b.type);
                continue;
            }
            if (!diffDirties) {
                continue;
            }
            HdDataSourceLocatorSet locators;
            if (a->world != b.world) {
                locators.insert(HdXformSchema::GetDefaultLocator());
            }
            if (a->visible != b.visible) {
                locators.insert(HdVisibilitySchema::GetDefaultLocator());
            }
            if (a->purpose != b.purpose) {
                locators.insert(HdPurposeSchema::GetDefaultLocator());
            }
            if (a->fieldBinding != b.fieldBinding) {
                locators.insert(HdVolumeFieldBindingSchema::GetDefaultLocator());
            }
            if (!(a->fieldFile == b.fieldFile)) {
                locators.insert(HdVolumeFieldSchema::GetDefaultLocator());
            }
            // Typeless prims, such as a prototype's root, serve nothing from their partition.
            if (b.partition >= 0 && !b.type.IsEmpty()) {
                const GeoUsdConvert& oc = *before->convert;
                const GeoUsdConvert& nc = *next;
                const std::size_t op = std::size_t(a->partition), np = std::size_t(b.partition);
                const bool inPrototype = !b.outerPrototype.IsEmpty();
                // Adopted values are the predecessor's own map, so identity answers without hashing
                // the pages; the signatures only decide when the old values were never built.
                bool changed = !sameSource;
                if (!changed) {
                    if (oc.isPartitionBuilt(op)) {
                        changed = !nc.isPartitionBuilt(np) || valuesOf(nc, np) != valuesOf(oc, op);
                    } else {
                        changed = oc.partitionSignature(op) != nc.partitionSignature(np);
                    }
                }
                if (changed && inPrototype && sameSource) {
                    // An instance change alters the instancer's signature, not its prototypes'.
                    const U64 h = prototypeHash(afterHashes, nc, np, b.outerPrototype);
                    changed = h == 0 || h != prototypeHash(beforeHashes, oc, op, a->outerPrototype);
                }
                if (changed) {
                    if (b.lod != eViewportLodFull) {
                        // A stand-in is computed from its whole prototype, with no property of its own to compare.
                        locators.insert(partitionLocators(b.type));
                    } else if (!inPrototype && !oc.isPartitionBuilt(op)) {
                        // Nothing read the old values, so there is nothing to compare them with.
                        locators.insert(partitionLocators(b.type));
                    } else {
                        const std::shared_ptr<const GeoUsdValueMap> ov = inPrototype ? nullptr : valuesOf(oc, op);
                        const std::shared_ptr<const GeoUsdValueMap> nv = inPrototype ? nullptr : valuesOf(nc, np);
                        std::set<TfToken> properties(a->properties.begin(), a->properties.end());
                        properties.insert(b.properties.begin(), b.properties.end());
                        for (const TfToken& property : properties) {
                            HdDataSourceLocator locator;
                            if (!locatorOf(b.type, property, &locator) || locators.Contains(locator)) {
                                continue;
                            }
                            const SdfPath pa = a->source.AppendProperty(property), pb = b.source.AppendProperty(property);
                            const bool same = property == UsdGeomTokens->prototypes ? sameField(oc, pa, nc, pb, SdfFieldKeys->TargetPaths) : sameAttribute(oc, ov.get(), pa, nc, nv.get(), pb);
                            if (!same) {
                                locators.insert(locator);
                            }
                        }
                        if (b.type == HdPrimTypeTokens->instancer) {
                            // Native protoIndices and every stand-in live on the Prim, not in a property.
                            if (a->prototypes != b.prototypes) {
                                locators.insert(HdInstancerTopologySchema::GetDefaultLocator());
                            } else if (a->protoIndices != b.protoIndices || a->lodSlots != b.lodSlots) {
                                locators.insert(HdInstancerTopologySchema::GetDefaultLocator().Append(HdInstancerTopologySchemaTokens->instanceIndices));
                            }
                        }
                        if (b.native) {
                            if (instanceTransforms(oc, ov.get(), a->instances) != instanceTransforms(nc, nv.get(), b.instances)) {
                                locators.insert(primvarLocator(HdInstancerTokens->instanceTransforms));
                            }
                        }
                    }
                }
            }
            if (!locators.IsEmpty()) {
                dirtied.emplace_back(path, locators);
            }
        }
        compareTimer.stop(valuesMs - snapshotValuesMs);
        if (_timing) {
            _timing("geoValues", valuesMs);
        }
    }

    prepared->next = std::move(after);
    prepared->dirtyKinds = classifyDirties(dirtied);

    return prepared;
}

void
GeoSceneIndex::commit(const Prepared& prepared,
                      const std::function<void(const HdSceneIndexObserver::AddedPrimEntries&)>& beforeAdding)
{
    bool stale = false;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        stale = _snapshot != prepared.base;
    }
    std::shared_ptr<const Prepared> redone;
    if (stale) {
        ++_staleCommits;
        // The convert has answered field queries since its adoption, so it cannot adopt again.
        redone = prepareFrom(prepared.convert, false, _IsObserved());
    }
    const Prepared& serving = redone ? *redone : prepared;
    if (serving.empty) {
        return;
    }
    const PhaseTimer commitTimer(_timing, "geoCommit");
    publish(serving, beforeAdding);
}

void
GeoSceneIndex::publish(const Prepared& prepared,
                       const std::function<void(const HdSceneIndexObserver::AddedPrimEntries&)>& beforeAdding)
{
    const PhaseTimer sendTimer(_timing, "geoSend");
    HdSceneIndexObserver::RemovedPrimEntries removed = prepared.removed;
    HdSceneIndexObserver::AddedPrimEntries added = prepared.added;
    HdSceneIndexObserver::DirtiedPrimEntries dirtied = prepared.dirtied;
    DirtyCounts dirtyKinds = prepared.dirtyKinds;
    const bool observed = _IsObserved();
    const std::shared_ptr<const Snapshot>& after = prepared.next;
    std::shared_ptr<const Bindings> bindingsBefore;
    std::shared_ptr<const GeoMaterialAssignment> assignment;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        bindingsBefore = _bindings;
        assignment = _assignment;
    }
    // Resolved here rather than in prepare(): the assignment may change between the two, and only
    // the stage lock held now orders it against setMaterialBindings().
    const std::shared_ptr<const Bindings> bindingsAfter = resolveBindings(*after, assignment.get());
    if (bindingsBefore || bindingsAfter) {
        std::set<SdfPath> addedPaths;
        for (const HdSceneIndexObserver::AddedPrimEntry& entry : added) {
            addedPaths.insert(entry.primPath);
        }
        std::vector<SdfPath> removedRoots;
        for (const HdSceneIndexObserver::RemovedPrimEntry& entry : removed) {
            removedRoots.push_back(entry.primPath);
        }
        const auto dropped = [&](const SdfPath& path) {
            if (!after->find(path)) {
                return true;
            }
            for (const SdfPath& root : removedRoots) {
                if (path.HasPrefix(root)) {
                    return true;
                }
            }

            return false;
        };
        const auto rebuilt = [&](const SdfPath& path) {
            return addedPaths.count(path) > 0;
        };
        HdSceneIndexObserver::DirtiedPrimEntries bindingDirties;
        Bindings::diff(bindingsBefore.get(), bindingsAfter.get(), rebuilt, dropped, &removed, &added, &bindingDirties);
        if (observed && !bindingDirties.empty()) {
            for (HdSceneIndexObserver::DirtiedPrimEntry& extra : bindingDirties) {
                const auto same = std::find_if(dirtied.begin(), dirtied.end(), [&extra](const HdSceneIndexObserver::DirtiedPrimEntry& entry) {
                    return entry.primPath == extra.primPath;
                });
                if (same == dirtied.end()) {
                    dirtied.push_back(std::move(extra));
                } else {
                    same->dirtyLocators.insert(extra.dirtyLocators);
                }
            }
            dirtyKinds = classifyDirties(dirtied);
        }
    }
    if (beforeAdding && !added.empty()) {
        beforeAdding(added);
    }
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _snapshot = after;
        _bindings = bindingsAfter;
    }
    ++_generation;
    _removedNotices += prepared.removed.size();
    _addedNotices += prepared.added.size();
    if (!observed) {
        return;
    }
    if (!removed.empty()) {
        _SendPrimsRemoved(removed);
    }
    if (!added.empty()) {
        _SendPrimsAdded(added);
    }
    if (!dirtied.empty()) {
        _dirtyPointsOnly += dirtyKinds.pointsOnly;
        _dirtyPointsAndExtent += dirtyKinds.pointsAndExtent;
        _dirtyXform += dirtyKinds.xform;
        _dirtyTopology += dirtyKinds.topology;
        _dirtyOther += dirtyKinds.other;
        _SendPrimsDirtied(dirtied);
    }
}

void
GeoSceneIndex::update(std::shared_ptr<GeoUsdConvert> next,
                      const std::function<void(const HdSceneIndexObserver::AddedPrimEntries&)>& beforeAdding)
{
    // Unobserved, dirties are dropped at commit, so the diff skips the value reads they need.
    commit(*prepareFrom(std::move(next), true, _IsObserved()), beforeAdding);
}

std::size_t
GeoSceneIndex::removedNoticeCount() const
{
    return _removedNotices;
}

std::size_t
GeoSceneIndex::addedNoticeCount() const
{
    return _addedNotices;
}

GeoSceneIndex::DirtyCounts
GeoSceneIndex::dirtyCounts() const
{
    DirtyCounts counts;
    counts.pointsOnly = _dirtyPointsOnly;
    counts.pointsAndExtent = _dirtyPointsAndExtent;
    counts.xform = _dirtyXform;
    counts.topology = _dirtyTopology;
    counts.other = _dirtyOther;

    return counts;
}

std::size_t
GeoSceneIndex::generation() const
{
    return _generation;
}

std::size_t
GeoSceneIndex::staleCommitCount() const
{
    return _staleCommits;
}

void
GeoSceneIndex::setTimingCallback(TimingCallback callback)
{
    _timing = std::move(callback);
}

NATRON_NAMESPACE_EXIT
