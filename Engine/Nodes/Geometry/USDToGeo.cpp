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

#include "USDToGeo.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/usdGeom/basisCurves.h>
#include <pxr/usd/usdGeom/gprim.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/points.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdVol/volume.h>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace {

void
writeReadList(GeoDetailBuilder& builder,
              const char* name,
              const std::vector<std::string>& entries)
{
    if (entries.empty()) {
        return;
    }
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageString;
    desc.isArray = true;
    builder.addAttribute(eGeoAttribClassDetail, desc).setStringArray(0, std::span<const std::string>(entries.data(), entries.size()));
}

bool
boolAt(const KnobBoolWPtr& knob,
       double time,
       ViewSpec view)
{
    const KnobBoolPtr locked = knob.lock();

    return locked && locked->getValueAtTime(time, 0, view);
}

std::string
stringOf(const KnobStringWPtr& knob)
{
    const KnobStringPtr locked = knob.lock();

    return locked ? locked->getValue() : std::string();
}

int
choiceOf(const KnobChoiceWPtr& knob)
{
    const KnobChoicePtr locked = knob.lock();

    return locked ? locked->getValue() : 0;
}

GeoBounds
geoBoundsFromRange(const PXR_NS::GfRange3d& range)
{
    GeoBounds bounds;
    if (range.IsEmpty()) {
        return bounds;
    }
    for (int i = 0; i < 3; ++i) {
        bounds.min[i] = range.GetMin()[i];
        bounds.max[i] = range.GetMax()[i];
    }

    return bounds;
}

bool
isReadableUnpacked(const PXR_NS::UsdPrim& prim)
{
    return prim.IsA<PXR_NS::UsdGeomMesh>() || prim.IsA<PXR_NS::UsdGeomPoints>() || prim.IsA<PXR_NS::UsdGeomBasisCurves>() || prim.IsA<PXR_NS::UsdVolVolume>();
}

bool
attributesMightVary(const PXR_NS::UsdPrim& prim,
                    bool withTransform)
{
    for (const PXR_NS::UsdAttribute& attribute : prim.GetAuthoredAttributes()) {
        if (!withTransform && PXR_NS::UsdGeomXformOp::IsXformOp(attribute)) {
            continue;
        }
        if (attribute.ValueMightBeTimeVarying()) {
            return true;
        }
    }

    return false;
}

// Whether a packed prim's transform or bounds may change over time.
bool
packedMightVary(const PXR_NS::UsdPrim& prim)
{
    if (SceneProjectionCameras::transformMightVary(prim)) {
        return true;
    }
    for (const PXR_NS::UsdPrim& descendant : PXR_NS::UsdPrimRange(prim, PXR_NS::UsdTraverseInstanceProxies())) {
        if (attributesMightVary(descendant, true)) {
            return true;
        }
    }

    return false;
}

// Whether an instancer read one packed primitive per instance may change over time: each
// instance takes its bounds from its prototype, which may lie anywhere on the stage.
bool
pointInstancesMightVary(const PXR_NS::UsdGeomPointInstancer& instancer)
{
    const PXR_NS::UsdPrim prim = instancer.GetPrim();
    if (packedMightVary(prim)) {
        return true;
    }
    PXR_NS::SdfPathVector prototypes;
    instancer.GetPrototypesRel().GetForwardedTargets(&prototypes);
    for (const PXR_NS::SdfPath& path : prototypes) {
        if (path.HasPrefix(prim.GetPath())) {
            continue;
        }
        const PXR_NS::UsdPrim prototype = prim.GetStage()->GetPrimAtPath(path);
        if (prototype && packedMightVary(prototype)) {
            return true;
        }
    }

    return false;
}

// Whether what geoUsdReadPrim() reads from the prim may change over time: its attributes, its
// GeomSubsets' or a volume's fields', its world transform, which is always baked in or recorded,
// and the primvars it inherits when those are read.
bool
unpackedMightVary(const PXR_NS::UsdPrim& prim,
                  bool inheritedPrimvars)
{
    if (attributesMightVary(prim, false) || SceneProjectionCameras::transformMightVary(prim)) {
        return true;
    }
    for (const PXR_NS::UsdPrim& child : prim.GetChildren()) {
        if (child.IsA<PXR_NS::UsdGeomSubset>() && attributesMightVary(child, true)) {
            return true;
        }
    }
    if (prim.IsA<PXR_NS::UsdVolVolume>()) {
        for (const auto& field : PXR_NS::UsdVolVolume(prim).GetFieldPaths()) {
            const PXR_NS::UsdPrim fieldPrim = prim.GetStage()->GetPrimAtPath(field.second);
            if (fieldPrim && attributesMightVary(fieldPrim, true)) {
                return true;
            }
        }
    }
    if (inheritedPrimvars) {
        for (PXR_NS::UsdPrim ancestor = prim.GetParent(); ancestor && !ancestor.IsPseudoRoot(); ancestor = ancestor.GetParent()) {
            for (const PXR_NS::UsdGeomPrimvar& primvar : PXR_NS::UsdGeomPrimvarsAPI(ancestor).GetPrimvarsWithValues()) {
                if (primvar.ValueMightBeTimeVarying()) {
                    return true;
                }
            }
        }
    }

    return false;
}

// Parses the purpose knob: purpose names separated by spaces or commas.
bool
parsePurposes(const std::string& text,
              PXR_NS::TfTokenVector* purposes,
              std::string* errorMessage)
{
    purposes->clear();
    std::string word;
    auto flush = [&]() {
        if (word.empty()) {
            return true;
        }
        PXR_NS::TfToken token;
        if (word == "default") {
            token = PXR_NS::UsdGeomTokens->default_;
        } else if (word == "render") {
            token = PXR_NS::UsdGeomTokens->render;
        } else if (word == "proxy") {
            token = PXR_NS::UsdGeomTokens->proxy;
        } else if (word == "guide") {
            token = PXR_NS::UsdGeomTokens->guide;
        } else {
            *errorMessage = QObject::tr("Purpose: \"%1\" is not a purpose; use default, render, proxy or guide.").arg(QString::fromStdString(word)).toStdString();

            return false;
        }
        if (std::find(purposes->begin(), purposes->end(), token) == purposes->end()) {
            purposes->push_back(token);
        }
        word.clear();

        return true;
    };
    for (char c : text) {
        if (c == ' ' || c == ',' || c == '\t') {
            if (!flush()) {
                return false;
            }
        } else {
            word.push_back(c);
        }
    }

    if (!flush()) {
        return false;
    }
    if (purposes->empty()) {
        *errorMessage = QObject::tr("Purpose: no purpose is listed; list at least one of default, render, proxy or guide.").toStdString();

        return false;
    }

    return true;
}

bool
hasKind(const PXR_NS::UsdPrim& prim,
        const PXR_NS::TfToken& baseKind)
{
    PXR_NS::TfToken kind;

    return PXR_NS::UsdModelAPI(prim).GetKind(&kind) && !kind.IsEmpty() && PXR_NS::KindRegistry::IsA(kind, baseKind);
}

// UsdPrimIsLoaded is false on every inactive prim, so it cannot be part of the predicate that
// reads them; the read stage loads every payload, so dropping it loses nothing.
PXR_NS::Usd_PrimFlagsPredicate
readPredicate(bool includeInactive)
{
    return includeInactive ? PXR_NS::Usd_PrimFlagsPredicate(PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract)
                           : PXR_NS::Usd_PrimFlagsPredicate(PXR_NS::UsdPrimDefaultPredicate);
}

struct TraversalWalk {
    USDToGeoTraversalEnum traversal = eUSDToGeoTraversalGprims;
    PXR_NS::TfTokenVector purposes;
    bool includeInactive = false;
    std::vector<PXR_NS::UsdPrim>* out = nullptr;
    std::unordered_set<PXR_NS::SdfPath, PXR_NS::SdfPath::Hash> seen;

    // A prim that is not imageable has no purpose of its own and hands its parent's down.
    static PXR_NS::UsdGeomImageable::PurposeInfo purposeInfoOf(const PXR_NS::UsdPrim& prim,
                                                               const PXR_NS::UsdGeomImageable::PurposeInfo& parent)
    {
        const PXR_NS::UsdGeomImageable imageable(prim);

        return imageable ? imageable.ComputePurposeInfo(parent) : parent;
    }

    static PXR_NS::UsdGeomImageable::PurposeInfo inheritedPurposeInfo(const PXR_NS::UsdPrim& prim)
    {
        for (PXR_NS::UsdPrim ancestor = prim.GetParent(); ancestor && !ancestor.IsPseudoRoot(); ancestor = ancestor.GetParent()) {
            if (const PXR_NS::UsdGeomImageable imageable = PXR_NS::UsdGeomImageable(ancestor)) {
                return imageable.ComputePurposeInfo();
            }
        }

        return PXR_NS::UsdGeomImageable::PurposeInfo();
    }

    bool allowed(const PXR_NS::TfToken& purpose) const
    {
        return std::find(purposes.begin(), purposes.end(), purpose) != purposes.end();
    }

    bool isTarget(const PXR_NS::UsdPrim& prim) const
    {
        switch (traversal) {
        case eUSDToGeoTraversalNone:
            return true;
        case eUSDToGeoTraversalComponents:
            return hasKind(prim, PXR_NS::KindTokens->component);
        case eUSDToGeoTraversalGprims:
            // An instancer is the drawn leaf of its hierarchy: its prototypes are only drawn
            // through it.
            return prim.IsA<PXR_NS::UsdGeomGprim>() || prim.IsA<PXR_NS::UsdGeomPointInstancer>();
        case eUSDToGeoTraversalGroups:
            return hasKind(prim, PXR_NS::KindTokens->group);
        }

        return true;
    }

    // Only the outermost target below a matched prim is taken, so a prim is never read twice
    // through its ancestor.
    void visit(const PXR_NS::UsdPrim& prim)
    {
        visit(prim, inheritedPurposeInfo(prim));
    }

    void visit(const PXR_NS::UsdPrim& prim,
               const PXR_NS::UsdGeomImageable::PurposeInfo& parentPurpose)
    {
        if (!includeInactive && !prim.IsActive()) {
            return;
        }
        // A purpose other than default is inherited by the whole subtree, so a prim with one
        // that is not read hides everything below it; a default-purpose group may still hold
        // render or proxy prims, and is walked into whatever is read.
        const PXR_NS::UsdGeomImageable::PurposeInfo purposeInfo = purposeInfoOf(prim, parentPurpose);
        const PXR_NS::TfToken purpose = PXR_NS::UsdGeomImageable(prim) && purposeInfo ? purposeInfo.purpose : PXR_NS::UsdGeomTokens->default_;
        const bool purposeRead = allowed(purpose);
        if (!purposeRead && purpose != PXR_NS::UsdGeomTokens->default_) {
            return;
        }
        if (isTarget(prim)) {
            if (purposeRead && seen.insert(prim.GetPath()).second) {
                out->push_back(prim);
            }

            return;
        }
        for (const PXR_NS::UsdPrim& child : prim.GetFilteredChildren(readPredicate(includeInactive))) {
            visit(child, purposeInfo);
        }
    }
};

// What a prim is read with: usdXform takes its space to the detail's, rootXform the detail's to
// world, so that usdXform * rootXform is its world transform.
struct PrimSpace {
    PXR_NS::GfMatrix4d usdXform { 1. };
    PXR_NS::GfMatrix4d rootXform { 1. };
};

// @p atFrame is set when the prim is the frame's own prim, whose space the detail's then is.
PrimSpace
primSpace(USDToGeoSpaceEnum space,
          const PXR_NS::GfMatrix4d& frameWorld,
          bool atFrame,
          const PXR_NS::GfMatrix4d& world)
{
    PrimSpace out;
    if (space == eUSDToGeoSpaceLocal || (space == eUSDToGeoSpaceComponent && atFrame)) {
        out.rootXform = world;

        return out;
    }
    double det = 0.;
    const PXR_NS::GfMatrix4d inverse = frameWorld.GetInverse(&det);
    // A frame that cannot be inverted leaves the prim in world space.
    if (space == eUSDToGeoSpaceWorld || std::abs(det) < 1e-12) {
        out.usdXform = world;

        return out;
    }
    out.usdXform = world * inverse;
    out.rootXform = frameWorld;

    return out;
}

// The world transform @p m in the detail's space, which @p rootXform takes to world.
PXR_NS::GfMatrix4d
inDetailSpace(const PXR_NS::GfMatrix4d& m,
              const PXR_NS::GfMatrix4d& rootXform)
{
    double det = 0.;
    const PXR_NS::GfMatrix4d inverse = rootXform.GetInverse(&det);

    return (std::abs(det) < 1e-12) ? m : m * inverse;
}

// The prims the read starts from, each matched prim folded into the outermost matched prim above
// it, and the frame they share.
struct ReadRoots {
    std::unordered_map<PXR_NS::SdfPath, PXR_NS::SdfPath, PXR_NS::SdfPath::Hash> rootOf;
    PXR_NS::SdfPath frame;

    void add(const std::vector<PXR_NS::SdfPath>& matches)
    {
        const std::unordered_set<PXR_NS::SdfPath, PXR_NS::SdfPath::Hash> matched(matches.begin(), matches.end());
        for (const PXR_NS::SdfPath& path : matches) {
            PXR_NS::SdfPath root = path;
            for (PXR_NS::SdfPath above = path.GetParentPath(); !above.IsEmpty(); above = above.GetParentPath()) {
                if (matched.count(above)) {
                    root = above;
                }
            }
            rootOf[path] = root;
        }
    }

    // Called for the roots that are read, so that unreadable matches do not widen the frame.
    void widenFrame(const PXR_NS::SdfPath& root)
    {
        if (frame.IsEmpty()) {
            frame = root;

            return;
        }
        while (!root.HasPrefix(frame)) {
            frame = frame.GetParentPath();
        }
    }
};

// What a packed primitive names and whether its source is active.
struct PackedRecord {
    GeoOffset primitive = 0;
    GeoOffset point = 0;
    std::string path;
    std::string name;
    bool active = true;
    // Only instances an instancer lists in invisibleIds are hidden; a prim's own visibility
    // stays on the prim it names.
    bool invisible = false;
    std::string rootPath;
    PXR_NS::GfMatrix4d usdXform { 1. };
    PXR_NS::GfMatrix4d rootXform { 1. };
};

// Fills @p fill over each run of consecutive primitives whose records give the same @p valueOf,
// so that a value shared by many primitives is stored once per page.
template <typename ValueOf, typename Fill>
void
fillRecordRuns(const std::vector<PackedRecord>& records,
               ValueOf valueOf,
               Fill fill)
{
    std::size_t i = 0;
    while (i < records.size()) {
        std::size_t j = i + 1;
        while (j < records.size() && (records[j].primitive == records[j - 1].primitive + 1) && (valueOf(records[j]) == valueOf(records[i]))) {
            ++j;
        }
        fill(std::size_t(records[i].primitive), std::size_t(records[j - 1].primitive) + 1, valueOf(records[i]));
        i = j;
    }
}

void
writePackedRecords(GeoDetailBuilder& builder,
                   const std::vector<PackedRecord>& records,
                   const std::string& pathAttribute,
                   const std::string& nameAttribute)
{
    if (records.empty()) {
        return;
    }
    const std::pair<const std::string*, bool> strings[] = { { &pathAttribute, true }, { &nameAttribute, false } };
    for (const auto& [name, isPath] : strings) {
        if (name->empty()) {
            continue;
        }
        GeoAttributeDesc desc;
        desc.name = *name;
        desc.storage = eGeoStorageString;
        GeoAttribute& attribute = builder.addAttribute(eGeoAttribClassPrimitive, desc);
        for (const PackedRecord& record : records) {
            attribute.setString(std::size_t(record.primitive), isPath ? record.path : record.name);
        }
    }
    const std::pair<const char*, std::string PackedRecord::*> recordedStrings[] = {
        { kGeoUsdSourcePathAttr, &PackedRecord::path },
        { kGeoUsdRootPathAttr, &PackedRecord::rootPath },
    };
    for (const auto& [name, member] : recordedStrings) {
        GeoAttributeDesc desc;
        desc.name = name;
        desc.storage = eGeoStorageString;
        GeoAttribute& attribute = builder.addAttribute(eGeoAttribClassPrimitive, desc);
        fillRecordRuns(
            records, [member = member](const PackedRecord& r) -> const std::string& { return r.*member; },
            [&](std::size_t begin, std::size_t end, const std::string& value) {
                const std::int32_t index = attribute.internString(value);
                attribute.fill<std::int32_t>(begin, end, std::span<const std::int32_t>(&index, 1));
            });
    }
    const std::pair<const char*, PXR_NS::GfMatrix4d PackedRecord::*> recordedMatrices[] = {
        { kGeoUsdXformAttr, &PackedRecord::usdXform },
        { kGeoUsdRootXformAttr, &PackedRecord::rootXform },
    };
    for (const auto& [name, member] : recordedMatrices) {
        GeoAttributeDesc desc;
        desc.name = name;
        desc.storage = eGeoStorageFloat64;
        desc.tupleSize = 16;
        GeoAttribute& attribute = builder.addAttribute(eGeoAttribClassPrimitive, desc);
        fillRecordRuns(
            records, [member = member](const PackedRecord& r) -> const PXR_NS::GfMatrix4d& { return r.*member; },
            [&](std::size_t begin, std::size_t end, const PXR_NS::GfMatrix4d& value) {
                const GeoMatrix4 m = geoMatrixFromUsd(value);
                attribute.fill<double>(begin, end, std::span<const double>(m.data(), m.size()));
            });
    }
    if (std::any_of(records.begin(), records.end(), [](const PackedRecord& r) { return r.invisible; })) {
        GeoAttributeDesc desc;
        desc.name = kGeoUsdVisibilityAttr;
        desc.storage = eGeoStorageString;
        GeoAttribute& attribute = builder.addAttribute(eGeoAttribClassPrimitive, desc);
        for (const PackedRecord& record : records) {
            attribute.setString(std::size_t(record.primitive), record.invisible ? "invisible" : "inherited");
        }
    }
    if (std::any_of(records.begin(), records.end(), [](const PackedRecord& r) { return !r.active; })) {
        GeoAttributeDesc desc;
        desc.name = kGeoUsdActiveAttr;
        desc.storage = eGeoStorageInt32;
        GeoAttribute& attribute = builder.addAttribute(eGeoAttribClassPrimitive, desc);
        for (const PackedRecord& record : records) {
            attribute.set<std::int32_t>(std::size_t(record.primitive), record.active ? 1 : 0);
        }
    }
}

struct PackedContext {
    GeoDetailBuilder& builder;
    PXR_NS::UsdGeomXformCache& xforms;
    PXR_NS::UsdGeomBBoxCache& bboxes;
    PXR_NS::UsdTimeCode time;
    USDToGeoPivotLocationEnum pivotLocation;
    std::vector<PackedRecord>& records;
    USDToGeoSpaceEnum space;
    PXR_NS::GfMatrix4d frameWorld;
    PXR_NS::SdfPath frame;
    // The root of the prims appended next.
    std::string rootPath;
};

GeoOffset
appendPacked(PackedContext& c,
             const PXR_NS::UsdPrim& source,
             const PXR_NS::GfMatrix4d& parentWorld,
             const PXR_NS::GfMatrix4d& worldUsd,
             bool active)
{
    const PrimSpace primSpaceOf = primSpace(c.space, c.frameWorld, source.GetPath() == c.frame, worldUsd);
    const GeoMatrix4 world = geoMatrixFromUsd(primSpaceOf.usdXform);
    const GeoBounds bounds = geoBoundsFromRange(c.bboxes.ComputeUntransformedBound(source).ComputeAlignedRange());
    std::array<double, 3> local = { 0., 0., 0. };
    if (c.pivotLocation == eUSDToGeoPivotLocationCentroid) {
        for (int i = 0; i < 3; ++i) {
            local[i] = 0.5 * (bounds.min[i] + bounds.max[i]);
        }
    }
    const std::array<double, 3> pivot = geoTransformPoint(world, local);
    const GeoOffset point = c.builder.appendPoints(1);
    c.builder.setPointPosition(point, pivot[0], pivot[1], pivot[2]);
    const GeoOffset primitive = geoAppendPackedUSD(c.builder, point, source.GetPath().GetString(),
                                                   geoMatrixFromUsd(inDetailSpace(parentWorld, primSpaceOf.rootXform)), world, bounds);
    c.records.push_back(PackedRecord { primitive, point, source.GetPath().GetString(), source.GetName().GetString(), active, false, c.rootPath,
                                       primSpaceOf.usdXform, primSpaceOf.rootXform });

    return primitive;
}

struct InstancerPrimvar {
    std::string usdName;
    std::string name;
    PXR_NS::SdfValueTypeName typeName;
    int elementSize = 1;
    bool constant = false;
    PXR_NS::VtValue value;
};

// The instancer's primvars that Import Primvars keeps, with their values at @p time.
std::vector<InstancerPrimvar>
instancerPrimvars(const PXR_NS::UsdPrim& prim,
                  PXR_NS::UsdTimeCode time,
                  const GeoUsdReadOptions& readOptions)
{
    std::vector<InstancerPrimvar> out;
    for (const PXR_NS::UsdGeomPrimvar& primvar : PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvarsWithValues()) {
        InstancerPrimvar entry;
        entry.usdName = primvar.GetPrimvarName().GetString();
        if (!geoNameMatchesPattern(readOptions.importPrimvars, entry.usdName) || !primvar.ComputeFlattened(&entry.value, time)) {
            continue;
        }
        entry.name = geoUsdPrimvarAttributeName(entry.usdName, readOptions);
        entry.typeName = primvar.GetTypeName();
        entry.elementSize = primvar.GetElementSize();
        entry.constant = primvar.GetInterpolation() == PXR_NS::UsdGeomTokens->constant;
        out.push_back(std::move(entry));
    }

    return out;
}

std::map<std::string, PXR_NS::VtValue>
instancerConstants(const PXR_NS::UsdPrim& prim,
                   PXR_NS::UsdTimeCode time,
                   const GeoUsdReadOptions& readOptions)
{
    std::map<std::string, PXR_NS::VtValue> constants;
    for (InstancerPrimvar& entry : instancerPrimvars(prim, time, readOptions)) {
        if (entry.constant) {
            constants[entry.name] = std::move(entry.value);
        }
    }

    return constants;
}

GeoAttribClassEnum
constantClassFor(const InstancerPrimvar& entry,
                 const GeoUsdReadOptions& readOptions)
{
    if (geoUsdConstantStaysOnDetail(entry.name, entry.typeName, readOptions)) {
        return eGeoAttribClassDetail;
    }

    return readOptions.constantClass;
}

struct InstancerInstances {
    PXR_NS::VtArray<PXR_NS::GfMatrix4d> transforms;
    PXR_NS::VtIntArray protoIndices;
    PXR_NS::SdfPathVector prototypes;
    PXR_NS::VtInt64Array ids;
    std::unordered_set<std::int64_t> inactive;
    std::size_t count = 0;

    std::int64_t idOf(std::size_t i) const
    {
        return (i < ids.size()) ? ids[i] : std::int64_t(i);
    }

    PXR_NS::UsdPrim prototypeOf(const PXR_NS::UsdStagePtr& stage,
                                std::size_t i) const
    {
        const int protoIndex = protoIndices[i];

        return (protoIndex >= 0 && std::size_t(protoIndex) < prototypes.size()) ? stage->GetPrimAtPath(prototypes[std::size_t(protoIndex)]) : PXR_NS::UsdPrim();
    }
};

// False when the instance transforms cannot be computed, and no instance is read.
bool
readInstances(const PXR_NS::UsdGeomPointInstancer& instancer,
              PXR_NS::UsdTimeCode time,
              InstancerInstances* out)
{
    const PXR_NS::UsdPrim prim = instancer.GetPrim();
    // The mask is applied by hand so that instance i keeps index i in the per-instance arrays.
    if (!instancer.ComputeInstanceTransformsAtTime(&out->transforms, time, time, PXR_NS::UsdGeomPointInstancer::IncludeProtoXform, PXR_NS::UsdGeomPointInstancer::IgnoreMask)) {
        return false;
    }
    instancer.GetProtoIndicesAttr().Get(&out->protoIndices, time);
    instancer.GetPrototypesRel().GetForwardedTargets(&out->prototypes);
    instancer.GetIdsAttr().Get(&out->ids, time);
    // ComputeMaskAtTime also masks invisibleIds, which are read as hidden instances rather than
    // dropped, so only inactiveIds decide whether an instance is active.
    PXR_NS::SdfInt64ListOp inactiveIdsOp;
    prim.GetMetadata(PXR_NS::UsdGeomTokens->inactiveIds, &inactiveIdsOp);
    const std::vector<std::int64_t> inactiveIdList = inactiveIdsOp.GetAppliedItems();
    out->inactive.insert(inactiveIdList.begin(), inactiveIdList.end());
    out->count = std::min(out->transforms.size(), out->protoIndices.size());

    return true;
}

// Whether appendPointInstances() writes the instancer's constants onto an instance it keeps; an
// instancer that does not must not weigh in on Primitive If Different.
bool
instancerWritesConstants(const PXR_NS::UsdGeomPointInstancer& instancer,
                         PXR_NS::UsdTimeCode time,
                         bool includeInactive)
{
    InstancerInstances instances;
    if (!readInstances(instancer, time, &instances) || instances.count == 0) {
        return false;
    }
    const PXR_NS::UsdStagePtr stage = instancer.GetPrim().GetStage();
    bool kept = false;
    for (std::size_t i = 0; i < instances.count; ++i) {
        if (!instances.prototypeOf(stage, i)) {
            return false;
        }
        kept = kept || includeInactive || instances.inactive.count(instances.idOf(i)) == 0;
    }

    return kept;
}

// One packed primitive per instance, on its prototype, with the instancer's per-instance data on
// the pivot points. Instances the instancer deactivates are dropped unless includeInactive.
void
appendPointInstances(PackedContext& c,
                     const PXR_NS::UsdGeomPointInstancer& instancer,
                     bool includeInactive,
                     const GeoUsdReadOptions& readOptions,
                     std::vector<GeoOffset>* dropped,
                     std::vector<std::string>* warnings)
{
    const PXR_NS::UsdPrim prim = instancer.GetPrim();
    const std::string context = prim.GetPath().GetString();
    InstancerInstances instances;
    if (!readInstances(instancer, c.time, &instances)) {
        warnings->push_back(context + ": the instance transforms could not be computed; no instance is read");

        return;
    }
    const PXR_NS::VtArray<PXR_NS::GfMatrix4d>& transforms = instances.transforms;
    PXR_NS::VtInt64Array invisibleIds;
    instancer.GetInvisibleIdsAttr().Get(&invisibleIds, c.time);
    const std::unordered_set<std::int64_t> invisible(invisibleIds.begin(), invisibleIds.end());

    const PXR_NS::GfMatrix4d instancerWorld = c.xforms.GetLocalToWorldTransform(prim);
    const PXR_NS::UsdStagePtr stage = prim.GetStage();
    const std::size_t count = instances.count;
    std::vector<std::size_t> pivots;
    std::vector<std::size_t> instancePrimitives;
    std::vector<std::size_t> instanceVertices;
    for (std::size_t i = 0; i < count; ++i) {
        const PXR_NS::UsdPrim prototype = instances.prototypeOf(stage, i);
        if (!prototype) {
            warnings->push_back(context + ": instance " + std::to_string(i) + " has no prototype and is skipped");
            continue;
        }
        const std::int64_t id = instances.idOf(i);
        const bool active = instances.inactive.count(id) == 0;
        const GeoOffset primitive = appendPacked(c, prototype, instancerWorld, transforms[i] * instancerWorld, active);
        PackedRecord& record = c.records.back();
        pivots.push_back(std::size_t(record.point));
        instancePrimitives.push_back(std::size_t(primitive));
        instanceVertices.push_back(std::size_t(c.builder.detail().topology().primitiveVertices(primitive).start));
        record.invisible = invisible.count(id) != 0;
        if (!active && !includeInactive) {
            dropped->push_back(primitive);
        }
    }
    if (pivots.empty()) {
        return;
    }
    // Instance k of the kept ones is instance k of the instancer only when none was skipped for
    // a missing prototype; otherwise the per-instance arrays no longer line up and are not read.
    if (pivots.size() != count) {
        warnings->push_back(context + ": instances without a prototype were skipped, so per-instance attributes are not read");

        return;
    }
    const std::pair<PXR_NS::UsdAttribute, const char*> perInstance[] = {
        { instancer.GetIdsAttr(), "id" },
        { instancer.GetVelocitiesAttr(), "v" },
        { instancer.GetAngularVelocitiesAttr(), "w" },
        { instancer.GetAccelerationsAttr(), "accel" },
    };
    for (const auto& [attribute, name] : perInstance) {
        PXR_NS::VtValue value;
        if (attribute.HasAuthoredValue() && attribute.Get(&value, c.time)) {
            geoUsdReadValue(c.builder, eGeoAttribClassPoint, name, attribute.GetTypeName(), 1, value, pivots, false, context, warnings);
        }
    }
    const std::vector<std::size_t> detailOffsets { 0 };
    for (const InstancerPrimvar& entry : instancerPrimvars(prim, c.time, readOptions)) {
        const bool nonTransforming = geoNameMatchesPattern(readOptions.nonTransformingPrimvars, entry.usdName);
        if (!entry.constant) {
            geoUsdReadValue(c.builder, eGeoAttribClassPoint, entry.name, entry.typeName, entry.elementSize, entry.value, pivots, nonTransforming, context, warnings);
            continue;
        }
        // An instance is one packed primitive on one point with one vertex, so a promoted
        // constant gets one copy per instance whatever the class.
        GeoAttribClassEnum cls = constantClassFor(entry, readOptions);
        const std::vector<std::size_t>* offsets = &detailOffsets;
        switch (cls) {
        case eGeoAttribClassPoint:
            offsets = &pivots;
            break;
        case eGeoAttribClassVertex:
            offsets = &instanceVertices;
            break;
        case eGeoAttribClassPrimitive:
            offsets = &instancePrimitives;
            break;
        default:
            cls = eGeoAttribClassDetail;
            break;
        }
        geoUsdReadValue(c.builder, cls, entry.name, entry.typeName, entry.elementSize, entry.value, *offsets, nonTransforming, context, warnings,
                        cls != eGeoAttribClassDetail);
    }
}

} // anonymous namespace

USDToGeo::USDToGeo(NodePtr node)
    : NativeEffectBase(node)
{
}

USDToGeo::~USDToGeo()
{
}

const NodeSpec*
USDToGeo::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDToGeo::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _primPattern.create(this, page, kUSDToGeoParamPrimPattern, tr("Prim Pattern"), tr("The prims to turn into geometry."));

    KnobChoicePtr traversal = createKnob<KnobChoice>(tr("Traversal"));
    traversal->setName(kUSDToGeoParamTraversal);
    traversal->setHintToolTip(tr("Which prims at or below each matched prim become geometry. Only the outermost prim of "
                                 "the chosen sort below a matched prim is taken, never one inside it.")
                                  .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("none", tr("No Traversal").toStdString(), tr("Each matched prim itself.").toStdString()));
        options.push_back(ChoiceOption("components", tr("Components").toStdString(), tr("Each prim of kind component.").toStdString()));
        options.push_back(ChoiceOption("gprims", tr("Gprims").toStdString(),
                                       tr("Each geometric prim (mesh, points, curves, shapes), and each point instancer.").toStdString()));
        options.push_back(ChoiceOption("groups", tr("Groups").toStdString(), tr("Each prim of kind group or assembly.").toStdString()));
        traversal->populateChoices(options);
    }
    traversal->setDefaultValue((int)eUSDToGeoTraversalGprims);
    traversal->setAnimationEnabled(false);
    page->addKnob(traversal);
    _traversal = traversal;

    KnobStringPtr purpose = createKnob<KnobString>(tr("Purpose"));
    purpose->setName(kUSDToGeoParamPurpose);
    purpose->setHintToolTip(tr("The purposes read, separated by spaces: at least one of default, render, proxy and guide. "
                               "A prim whose computed purpose is render, proxy or guide and not listed is not read, nor is "
                               "anything below it. A default-purpose prim is not read unless default is listed, but the "
                               "prims below it are still searched.")
                                .toStdString());
    purpose->setDefaultValue("default render proxy");
    purpose->setAnimationEnabled(false);
    page->addKnob(purpose);
    _purpose = purpose;

    KnobBoolPtr excludeInactive = createKnob<KnobBool>(tr("Exclude Inactive Primitives"));
    excludeInactive->setName(kUSDToGeoParamExcludeInactivePrimitives);
    excludeInactive->setHintToolTip(tr("On, inactive prims are not read. Off, they are read and their primitives get "
                                       "usdactive set to 0 (1 on the others), so the scene they are written back to can "
                                       "reactivate them or keep them inactive.")
                                        .toStdString());
    excludeInactive->setDefaultValue(true);
    excludeInactive->setAnimationEnabled(false);
    page->addKnob(excludeInactive);
    _excludeInactive = excludeInactive;

    KnobBoolPtr pointInstances = createKnob<KnobBool>(tr("Import Point Instances"));
    pointInstances->setName(kUSDToGeoParamImportPointInstances);
    pointInstances->setHintToolTip(tr("When packed, off, a point instancer becomes one packed primitive. On, each of its "
                                      "instances becomes a packed primitive on its prototype, placed by the instance's "
                                      "transform, with the instancer's ids, velocities, angular velocities, accelerations "
                                      "and per-instance primvars on its point as id, v, w, accel and the primvar names; "
                                      "its constant primvars go where Promote Constants says. Path Attribute and Name Attribute then hold the prototype's path and name, and "
                                      "instances listed in invisibleIds get usdvisibility set to invisible.")
                                       .toStdString());
    pointInstances->setDefaultValue(false);
    pointInstances->setAnimationEnabled(false);
    page->addKnob(pointInstances);
    _importPointInstances = pointInstances;

    KnobChoicePtr timeSample = createKnob<KnobChoice>(tr("Time Sample"));
    timeSample->setName(kUSDToGeoParamTimeSample);
    timeSample->setHintToolTip(tr("Whether the scene is read at the current frame or at one fixed frame.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("animated", tr("Animated").toStdString(), tr("Read at the frame being rendered.").toStdString()));
        options.push_back(ChoiceOption("static", tr("Static").toStdString(),
                                       tr("Read at Import Frame whatever the frame; the geometry is the same at every frame.").toStdString()));
        timeSample->populateChoices(options);
    }
    timeSample->setDefaultValue((int)eUSDToGeoTimeSampleAnimated);
    timeSample->setAnimationEnabled(false);
    page->addKnob(timeSample);
    _timeSample = timeSample;

    KnobDoublePtr importFrame = createKnob<KnobDouble>(tr("Import Frame"));
    importFrame->setName(kUSDToGeoParamImportFrame);
    importFrame->setHintToolTip(tr("With Time Sample set to Static, the frame the scene is read at.").toStdString());
    importFrame->setDefaultValue(1.);
    importFrame->setAnimationEnabled(false);
    page->addKnob(importFrame);
    _importFrame = importFrame;

    KnobStringPtr pathAttribute = createKnob<KnobString>(tr("Path Attribute"));
    pathAttribute->setName(kUSDToGeoParamPathAttribute);
    pathAttribute->setHintToolTip(tr("The primitive string attribute that holds the path of the prim each primitive came "
                                     "from (a point attribute for a points prim). Blank writes none.")
                                      .toStdString());
    pathAttribute->setDefaultValue("path");
    pathAttribute->setAnimationEnabled(false);
    page->addKnob(pathAttribute);
    _pathAttribute = pathAttribute;

    KnobStringPtr nameAttribute = createKnob<KnobString>(tr("Name Attribute"));
    nameAttribute->setName(kUSDToGeoParamNameAttribute);
    nameAttribute->setHintToolTip(tr("The primitive string attribute that holds the name of the prim each primitive came "
                                     "from, the last element of its path. Blank writes none.")
                                      .toStdString());
    nameAttribute->setDefaultValue("");
    nameAttribute->setAnimationEnabled(false);
    page->addKnob(nameAttribute);
    _nameAttribute = nameAttribute;

    KnobChoicePtr pivot = createKnob<KnobChoice>(tr("Pivot Location"));
    pivot->setName(kUSDToGeoParamPivotLocation);
    pivot->setHintToolTip(tr("When packed, where each packed primitive's point goes. The point does not move the "
                             "contents.")
                              .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("centroid", tr("Centroid").toStdString(), tr("The centre of the prim's bounds, in the geometry's space.").toStdString()));
        options.push_back(ChoiceOption("origin", tr("Origin").toStdString(), tr("The prim's origin, in the geometry's space.").toStdString()));
        pivot->populateChoices(options);
    }
    pivot->setDefaultValue((int)eUSDToGeoPivotLocationCentroid);
    pivot->setAnimationEnabled(false);
    page->addKnob(pivot);
    _pivotLocation = pivot;

    KnobBoolPtr unpack = createKnob<KnobBool>(tr("Unpack").toStdString());
    unpack->setName(kUSDToGeoParamUnpack);
    unpack->setHintToolTip(tr("Off, each prim becomes one packed primitive holding its path, transforms and bounds, "
                              "and no point is read. On, meshes, points and curves are read as polygons, points and "
                              "curves sharing one point pool, and volumes' OpenVDB fields with a file as VDB "
                              "primitives; other prims are skipped.")
                               .toStdString());
    unpack->setDefaultValue(true);
    unpack->setAnimationEnabled(false);
    page->addKnob(unpack);
    _unpack = unpack;

    KnobChoicePtr space = createKnob<KnobChoice>(tr("Space").toStdString());
    space->setName(kUSDToGeoParamSpace);
    space->setHintToolTip(tr("The space the geometry is read in, packed or unpacked. Each primitive records what was "
                             "baked into it: usdsourcepath, the prim it was read from; usdrootpath, the selected prim it "
                             "was read beneath; usdxform, from the prim's space to the geometry's; usdrootxform, from "
                             "the geometry's space to world space.")
                              .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("component", tr("Component").toStdString(),
                                       tr("The transform of each selected prim and of its ancestors is removed, so a "
                                          "selected component sits at the origin; the transforms beneath it are baked "
                                          "in, so it looks assembled. Several selected prims share the frame of their "
                                          "nearest common ancestor, so they keep their placement. USDRead's up-axis and units correction "
                                          "is removed with them, so the component is in the scene file's own up axis and units.")
                                           .toStdString()));
        options.push_back(ChoiceOption("world", tr("World").toStdString(), tr("Every transform is baked in.").toStdString()));
        options.push_back(ChoiceOption("local", tr("Local").toStdString(),
                                       tr("No transform is baked in: each prim's geometry stays in its own space.").toStdString()));
        space->populateChoices(options);
    }
    space->setDefaultValue((int)eUSDToGeoSpaceComponent);
    space->setAnimationEnabled(false);
    page->addKnob(space);
    _space = space;

    KnobStringPtr importPrimvars = createKnob<KnobString>(tr("Import Primvars"));
    importPrimvars->setName(kUSDToGeoParamImportPrimvars);
    importPrimvars->setHintToolTip(tr("When unpacked, the primvars read, as space-separated globs over their USD names "
                                      "(displayColor, st); a glob starting with ^ removes what it matches. displayColor "
                                      "becomes Cd.")
                                       .toStdString());
    importPrimvars->setDefaultValue("*");
    importPrimvars->setAnimationEnabled(false);
    page->addKnob(importPrimvars);
    _importPrimvars = importPrimvars;

    KnobBoolPtr inherited = createKnob<KnobBool>(tr("Import Inherited Primvars"));
    inherited->setName(kUSDToGeoParamImportInheritedPrimvars);
    inherited->setHintToolTip(tr("When unpacked, also reads the constant primvars a prim inherits from its ancestors, "
                                 "filtered by Import Primvars. The prim's own primvar wins over an inherited one of the "
                                 "same name.")
                                  .toStdString());
    inherited->setDefaultValue(false);
    inherited->setAnimationEnabled(false);
    page->addKnob(inherited);
    _importInheritedPrimvars = inherited;

    KnobChoicePtr promote = createKnob<KnobChoice>(tr("Promote Constants"));
    promote->setName(kUSDToGeoParamPromoteConstants);
    promote->setHintToolTip(tr("When unpacked, or when point instances are imported, where constant primvars go, and "
                               "the constant normals, widths and custom attributes that hold one value for the whole "
                               "prim. On the detail, one value stands for every prim read; promoted, each prim's own "
                               "value is copied onto its elements. An instancer's constant primvars are promoted onto "
                               "its instances.")
                                .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("primitiveIfDifferent", tr("Primitive If Different").toStdString(),
                                       tr("A detail attribute when every prim read holds the same value, otherwise a "
                                          "primitive attribute holding each prim's value. A bool value becomes a group, "
                                          "which the detail cannot hold, so it is always promoted.")
                                           .toStdString()));
        options.push_back(ChoiceOption("primitive", tr("Primitive").toStdString(),
                                       tr("A primitive attribute on every primitive of the prim, so prims read the same "
                                          "way whether or not their values match. A points prim has no primitives and "
                                          "takes it on its points.")
                                           .toStdString()));
        options.push_back(ChoiceOption("point", tr("Point").toStdString(), tr("A point attribute on every point of the prim.").toStdString()));
        options.push_back(ChoiceOption("vertex", tr("Vertex").toStdString(),
                                       tr("A vertex attribute on every vertex of the prim; a points prim takes it on its points.").toStdString()));
        options.push_back(ChoiceOption("detail", tr("Detail").toStdString(),
                                       tr("A detail attribute; where prims hold different values, the last prim read wins.").toStdString()));
        promote->populateChoices(options);
    }
    promote->setDefaultValue((int)eUSDToGeoPromoteConstantsPrimitiveIfDifferent);
    promote->setAnimationEnabled(false);
    page->addKnob(promote);
    _promoteConstants = promote;

    KnobStringPtr importAttributes = createKnob<KnobString>(tr("Import Attributes"));
    importAttributes->setName(kUSDToGeoParamImportAttributes);
    importAttributes->setHintToolTip(tr("When unpacked, the custom attributes read besides the primitives' primvars, as "
                                        "globs over their names. Schema attributes are not matched. A custom attribute "
                                        "has no interpolation, so it becomes a point, vertex or primitive attribute when "
                                        "its array holds one value per point, vertex or primitive, and a detail "
                                        "attribute otherwise.")
                                         .toStdString());
    importAttributes->setDefaultValue("");
    importAttributes->setAnimationEnabled(false);
    page->addKnob(importAttributes);
    _importAttributes = importAttributes;

    KnobStringPtr nonTransforming = createKnob<KnobString>(tr("Non Transforming Primvars"));
    nonTransforming->setName(kUSDToGeoParamNonTransformingPrimvars);
    nonTransforming->setHintToolTip(tr("When unpacked, globs over the primvars read as plain values rather than points, "
                                       "vectors or normals, so transforming the geometry leaves them as they are. rest "
                                       "positions are the usual case.")
                                        .toStdString());
    nonTransforming->setDefaultValue("rest");
    nonTransforming->setAnimationEnabled(false);
    page->addKnob(nonTransforming);
    _nonTransformingPrimvars = nonTransforming;

    KnobBoolPtr translateSt = createKnob<KnobBool>(tr("Translate ST To UV"));
    translateSt->setName(kUSDToGeoParamTranslateStToUv);
    translateSt->setHintToolTip(tr("When unpacked, reads the st primvar as the uv attribute the geometry nodes use. Off, "
                                   "it stays st.")
                                    .toStdString());
    translateSt->setDefaultValue(true);
    translateSt->setAnimationEnabled(false);
    page->addKnob(translateSt);
    _translateStToUv = translateSt;

    KnobBoolPtr materialPath = createKnob<KnobBool>(tr("Import Material Path"));
    materialPath->setName(kUSDToGeoParamImportMaterialPath);
    materialPath->setHintToolTip(tr("When unpacked, writes the path of the material bound to each prim on its primitives "
                                    "as the usdmaterialpath attribute. Faces of a GeomSubset with its own binding get "
                                    "the subset's material.")
                                     .toStdString());
    materialPath->setDefaultValue(true);
    materialPath->setAnimationEnabled(false);
    page->addKnob(materialPath);
    _importMaterialPath = materialPath;

    updateEnabled();
}

bool
USDToGeo::isStatic() const
{
    return choiceOf(_timeSample) == (int)eUSDToGeoTimeSampleStatic;
}

bool
USDToGeo::isOutputTimeInvariantWhateverInputs() const
{
    return isStatic();
}

void
USDToGeo::updateEnabled()
{
    const KnobBoolPtr unpackKnob = _unpack.lock();
    if (!unpackKnob) {
        return;
    }
    const bool unpack = unpackKnob->getValue();
    const KnobIPtr unpackedOnly[] = {
        _importPrimvars.lock(),
        _importInheritedPrimvars.lock(),
        _importAttributes.lock(),
        _nonTransformingPrimvars.lock(),
        _translateStToUv.lock(),
        _importMaterialPath.lock(),
    };
    for (const KnobIPtr& knob : unpackedOnly) {
        if (knob) {
            knob->setAllDimensionsEnabled(unpack);
        }
    }
    const KnobIPtr packedOnly[] = { _pivotLocation.lock(), _importPointInstances.lock() };
    for (const KnobIPtr& knob : packedOnly) {
        if (knob) {
            knob->setAllDimensionsEnabled(!unpack);
        }
    }
    if (const KnobChoicePtr promote = _promoteConstants.lock()) {
        const KnobBoolPtr pointInstances = _importPointInstances.lock();
        promote->setAllDimensionsEnabled(unpack || (pointInstances && pointInstances->getValue()));
    }
    if (const KnobDoublePtr importFrame = _importFrame.lock()) {
        importFrame->setAllDimensionsEnabled(isStatic());
    }
}

void
USDToGeo::onKnobsLoaded()
{
    updateEnabled();
}

bool
USDToGeo::knobChanged(KnobI* k,
                      ValueChangedReasonEnum /*reason*/,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    const KnobIPtr drivers[] = { _unpack.lock(), _timeSample.lock(), _importPointInstances.lock() };
    for (const KnobIPtr& driver : drivers) {
        if (driver && (k == driver.get())) {
            updateEnabled();

            return true;
        }
    }

    return false;
}

StatusEnum
USDToGeo::getPreferredMetadataAt(double /*time*/,
                                 ViewIdx /*view*/,
                                 NodeMetadata& metadata)
{
    // A static sample reads one frame of the input whatever the time, so the geometry is the same
    // at every frame and the cache need not key it by time.
    if (isStatic()) {
        return eStatusOK;
    }
    // The input scene's payload is the same at every frame while its prims may be animated, so
    // until a render has looked at the prims the geometry must be taken to vary.
    bool varying = true;
    {
        std::lock_guard<std::mutex> lock(_varyingMutex);
        if (_varyingKnown && (_varyingHash == getHash())) {
            varying = _varying;
        }
    }
    if (varying) {
        metadata.setIsFrameVarying(true);
    }

    return eStatusOK;
}

void
USDToGeo::setFrameVarying(U64 hash,
                          bool varying)
{
    {
        std::lock_guard<std::mutex> lock(_varyingMutex);
        const bool before = (_varyingKnown && (_varyingHash == hash)) ? _varying : true;
        _varyingHash = hash;
        _varyingKnown = true;
        _varying = varying;
        if ((before == varying) || (getHash() != hash)) {
            return;
        }
    }
    dropCachedMetadataDownstream();
}

StatusEnum
USDToGeo::renderGeometry(const GeoRenderActionArgs& args,
                         GeoDetailConstPtr* outputDetail,
                         std::string* errorMessage)
{
    const std::string pattern = _primPattern.getExpression();
    const bool unpack = boolAt(_unpack, args.time, args.view);
    const USDToGeoSpaceEnum space = (USDToGeoSpaceEnum)choiceOf(_space);
    const bool staticSample = isStatic();
    const KnobDoublePtr importFrameKnob = _importFrame.lock();
    const double readFrame = (staticSample && importFrameKnob) ? importFrameKnob->getValue() : args.time;
    const USDToGeoTraversalEnum traversal = (USDToGeoTraversalEnum)choiceOf(_traversal);
    const USDToGeoPivotLocationEnum pivotLocation = (USDToGeoPivotLocationEnum)choiceOf(_pivotLocation);
    const bool includeInactive = !boolAt(_excludeInactive, args.time, args.view);
    const bool pointInstances = !unpack && boolAt(_importPointInstances, args.time, args.view);
    const std::string pathAttribute = stringOf(_pathAttribute);
    const std::string nameAttribute = stringOf(_nameAttribute);

    GeoUsdReadOptions readOptions;
    readOptions.pathAttribute = pathAttribute;
    readOptions.nameAttribute = nameAttribute;
    readOptions.importPrimvars = stringOf(_importPrimvars);
    readOptions.importInheritedPrimvars = boolAt(_importInheritedPrimvars, args.time, args.view);
    readOptions.importAttributes = stringOf(_importAttributes);
    readOptions.nonTransformingPrimvars = stringOf(_nonTransformingPrimvars);
    readOptions.translateStToUv = boolAt(_translateStToUv, args.time, args.view);
    readOptions.importMaterialPath = boolAt(_importMaterialPath, args.time, args.view);
    const USDToGeoPromoteConstantsEnum promote = (USDToGeoPromoteConstantsEnum)choiceOf(_promoteConstants);
    switch (promote) {
    case eUSDToGeoPromoteConstantsPrimitiveIfDifferent:
    case eUSDToGeoPromoteConstantsPrimitive:
        readOptions.constantClass = eGeoAttribClassPrimitive;
        break;
    case eUSDToGeoPromoteConstantsPoint:
        readOptions.constantClass = eGeoAttribClassPoint;
        break;
    case eUSDToGeoPromoteConstantsVertex:
        readOptions.constantClass = eGeoAttribClassVertex;
        break;
    case eUSDToGeoPromoteConstantsDetail:
        readOptions.constantClass = eGeoAttribClassDetail;
        break;
    }
    const bool promoteIfDifferent = promote == eUSDToGeoPromoteConstantsPrimitiveIfDifferent;
    // Filled once the prims to read are known: whether a value differs is a property of them all.
    std::set<std::string> sharedConstants;
    if (promoteIfDifferent) {
        readOptions.detailConstants = &sharedConstants;
    }

    PXR_NS::TfTokenVector purposes;
    if (!PrimSelector::validate(pattern, errorMessage) || !parsePurposes(stringOf(_purpose), &purposes, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    ScenePayload scene;
    const EffectInstancePtr input = getInput(0);
    if (input && !PrimSelector::isBlank(pattern)) {
        if (input->evaluateScene(EvaluateSceneArgs(readFrame, args.view), &scene, errorMessage) != eRenderRoIRetCodeOk) {
            if (errorMessage->empty()) {
                *errorMessage = tr("The input scene could not be evaluated.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
    }
    // Taken after the input's evaluation: a reader's first evaluation walks its file and moves its
    // hash, and so this node's, and the answer must be kept under the hash the metadata will see.
    const U64 hash = getHash();

    std::vector<std::string> skipped;
    std::vector<std::string> warnings;
    bool varying = false;
    const StatusEnum status = renderGeometryGenerator([&](GeoDetailBuilder& builder, std::string* error) {
        if (scene.isEmpty()) {
            return eStatusOK;
        }
        // A geometry render has no viewer load set, and the detail it makes is cached and shared by
        // every consumer, so the pattern is matched against the whole scene, payloads included.
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(scene, SceneLoadSet::everything(), error);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (error->empty()) {
                *error = tr("USD could not compose the input scene.").toStdString();
            }

            return eStatusFailed;
        }
        std::vector<PXR_NS::SdfPath> matches;
        const bool selected = SceneOps::selectPrimsWithPredicate(stage, pattern, &matches, error, readPredicate(includeInactive));
        if (!selected) {
            return eStatusFailed;
        }
        ReadRoots roots;
        roots.add(matches);
        std::vector<PXR_NS::UsdPrim> prims;
        // The root each prim of prims was reached from.
        std::vector<std::string> rootPaths;
        {
            TraversalWalk walk;
            walk.traversal = traversal;
            walk.purposes = purposes;
            walk.includeInactive = includeInactive;
            walk.out = &prims;
            for (const PXR_NS::SdfPath& path : matches) {
                const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
                if (!prim || prim.IsInstanceProxy()) {
                    skipped.push_back(path.GetString());
                    continue;
                }
                const PXR_NS::SdfPath& root = roots.rootOf[path];
                roots.widenFrame(root);
                walk.visit(prim);
                rootPaths.resize(prims.size(), root.GetString());
            }
        }

        const AppInstancePtr app = getApp();
        const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
        const PXR_NS::UsdTimeCode time(SceneOps::frameToTimeCode(scene, readFrame, fps));
        PXR_NS::UsdGeomXformCache xforms(time);
        std::vector<std::string> readPrims;
        PXR_NS::GfMatrix4d frameWorld(1.);
        if (space == eUSDToGeoSpaceComponent && !roots.frame.IsEmpty() && roots.frame != PXR_NS::SdfPath::AbsoluteRootPath()) {
            const PXR_NS::UsdPrim framePrim = stage->GetPrimAtPath(roots.frame);
            frameWorld = xforms.GetLocalToWorldTransform(framePrim);
        }

        if (!unpack) {
            PXR_NS::UsdGeomBBoxCache bboxes(time, purposes, true);
            std::vector<PackedRecord> records;
            std::vector<GeoOffset> dropped;
            PackedContext context { builder, xforms, bboxes, time, pivotLocation, records, space, frameWorld, roots.frame, std::string() };
            if (pointInstances && promoteIfDifferent) {
                std::vector<std::map<std::string, PXR_NS::VtValue>> perInstancer;
                for (const PXR_NS::UsdPrim& prim : prims) {
                    if (prim.IsA<PXR_NS::UsdGeomPointInstancer>() && instancerWritesConstants(PXR_NS::UsdGeomPointInstancer(prim), time, includeInactive)) {
                        perInstancer.push_back(instancerConstants(prim, time, readOptions));
                    }
                }
                sharedConstants = geoUsdSharedConstants(perInstancer);
            }
            for (std::size_t i = 0; i < prims.size(); ++i) {
                const PXR_NS::UsdPrim& prim = prims[i];
                if (!prim.IsA<PXR_NS::UsdGeomImageable>()) {
                    skipped.push_back(prim.GetPath().GetString());
                    continue;
                }
                context.rootPath = rootPaths[i];
                if (pointInstances && prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
                    varying = varying || pointInstancesMightVary(PXR_NS::UsdGeomPointInstancer(prim));
                    appendPointInstances(context, PXR_NS::UsdGeomPointInstancer(prim), includeInactive, readOptions, &dropped, &warnings);
                    continue;
                }
                varying = varying || packedMightVary(prim);
                bool resetsXformStack = false;
                const PXR_NS::GfMatrix4d local = xforms.GetLocalTransformation(prim, &resetsXformStack);
                const PXR_NS::GfMatrix4d parentWorld = resetsXformStack ? PXR_NS::GfMatrix4d(1.) : xforms.GetParentToWorldTransform(prim);
                appendPacked(context, prim, parentWorld, local * parentWorld, prim.IsActive());
                readPrims.push_back(prim.GetPath().GetString());
            }
            writePackedRecords(builder, records, pathAttribute, nameAttribute);
            if (!dropped.empty()) {
                builder.deletePrimitives(std::span<const GeoOffset>(dropped.data(), dropped.size()), true);
            }
            writeReadList(builder, kGeoUsdReadPrimsAttr, readPrims);

            return eStatusOK;
        }

        if (promoteIfDifferent) {
            std::vector<std::map<std::string, PXR_NS::VtValue>> perPrim;
            for (const PXR_NS::UsdPrim& prim : prims) {
                if (!isReadableUnpacked(prim)) {
                    continue;
                }
                const PrimSpace primSpaceOf = primSpace(space, frameWorld, prim.GetPath() == roots.frame, xforms.GetLocalToWorldTransform(prim));
                const bool bake = space != eUSDToGeoSpaceLocal;
                if (std::optional<std::map<std::string, PXR_NS::VtValue>> constants = geoUsdReadConstants(prim, time, bake ? &primSpaceOf.usdXform : nullptr, readOptions)) {
                    perPrim.push_back(std::move(*constants));
                }
            }
            sharedConstants = geoUsdSharedConstants(perPrim);
        }
        // Prims that store one attribute at different interpolations read it into one class, or
        // each class would hold defaults wherever another prim had the values.
        std::vector<std::map<std::string, GeoUsdReadClass>> perPrimClasses;
        for (const PXR_NS::UsdPrim& prim : prims) {
            if (!isReadableUnpacked(prim)) {
                continue;
            }
            if (std::optional<std::map<std::string, GeoUsdReadClass>> classes = geoUsdReadClasses(prim, time, readOptions)) {
                perPrimClasses.push_back(std::move(*classes));
            }
        }
        const std::map<std::string, GeoAttribClassEnum> attributeClasses = geoUsdCombineReadClasses(perPrimClasses, readOptions);
        readOptions.attributeClasses = &attributeClasses;
        // Volume grids can be large files read whole, so a cancelled render stops between them.
        const GeoVDBAbortFunc readAborted = [this]() { return aborted(); };
        for (std::size_t i = 0; i < prims.size(); ++i) {
            if (aborted()) {
                *error = "aborted";

                return eStatusFailed;
            }
            const PXR_NS::UsdPrim& prim = prims[i];
            if (!isReadableUnpacked(prim)) {
                skipped.push_back(prim.GetPath().GetString());
                continue;
            }
            varying = varying || unpackedMightVary(prim, readOptions.importInheritedPrimvars);
            const PrimSpace primSpaceOf = primSpace(space, frameWorld, prim.GetPath() == roots.frame, xforms.GetLocalToWorldTransform(prim));
            readOptions.rootPath = rootPaths[i];
            readOptions.rootXform = &primSpaceOf.rootXform;
            std::string readError;
            const bool bake = space != eUSDToGeoSpaceLocal;
            // Only a prim that gets owners carries its source path, so only such a prim is listed:
            // a listed prim with no owners would read as removed and be deactivated.
            const bool pointOwners = prim.IsA<PXR_NS::UsdGeomPoints>();
            const auto ownerCount = [&] {
                const GeoDetail& d = builder.detail();

                return pointOwners ? d.pointMap().offsetSize() : d.primitiveMap().offsetSize();
            };
            const GeoOffset ownersBefore = ownerCount();
            if (geoUsdReadPrim(prim, time, bake ? &primSpaceOf.usdXform : nullptr, readOptions, builder, &warnings, &readError, readAborted)) {
                if (ownerCount() > ownersBefore) {
                    readPrims.push_back(prim.GetPath().GetString());
                }
            } else {
                if (aborted()) {
                    *error = "aborted";

                    return eStatusFailed;
                }
                skipped.push_back(prim.GetPath().GetString() + ": " + readError);
            }
        }
        readOptions.rootXform = nullptr;
        readOptions.attributeClasses = nullptr;
        writeReadList(builder, kGeoUsdReadPrimsAttr, readPrims);
        // A value of a type geometry cannot hold is skipped with a warning; listing it would block
        // it on a round trip that never touched it.
        std::vector<std::string> readAttributes;
        {
            const GeoDetail& read = builder.detail();
            for (std::string& entry : geoUsdReadAttributeRecord(perPrimClasses)) {
                const std::string name = entry.substr(entry.find(' ') + 1);
                bool held = false;
                for (GeoAttribClassEnum cls : { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive, eGeoAttribClassDetail }) {
                    held = held || (read.findAttribute(cls, name) != nullptr);
                }
                if (held) {
                    readAttributes.push_back(std::move(entry));
                }
            }
        }
        writeReadList(builder, kGeoUsdReadAttributesAttr, readAttributes);

        return eStatusOK;
    },
                                                      outputDetail, errorMessage);
    if (status != eStatusOK) {
        // A cancelled render is not an error the node should show.
        if (aborted()) {
            return status;
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return status;
    }
    setFrameVarying(hash, varying && !staticSample);

    if (skipped.empty() && warnings.empty()) {
        clearPersistentMessage(false);

        return eStatusOK;
    }
    QString message;
    if (!skipped.empty()) {
        message = unpack ? tr("Skipped, not a mesh, points, curves or volume prim (or an instance proxy):")
                         : tr("Skipped, not an imageable prim (or an instance proxy):");
        for (const std::string& entry : skipped) {
            message += QString::fromUtf8("\n  ") + QString::fromStdString(entry);
        }
    }
    for (const std::string& warning : warnings) {
        if (!message.isEmpty()) {
            message += QString::fromUtf8("\n");
        }
        message += QString::fromStdString(warning);
    }
    setPersistentMessage(eMessageTypeInfo, message.toStdString());

    return eStatusOK;
} // USDToGeo::renderGeometry

NATRON_NAMESPACE_EXIT
