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

#include "Gui/SceneDrawBoxes.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoSceneIndex.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Scene/SceneTeardown.h"

#ifdef emit
#define NATRON_SCENEDRAWBOXES_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/bbox3d.h>
#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/range3d.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/basisCurves.h>
#include <pxr/usd/usdGeom/boundable.h>
#include <pxr/usd/usdGeom/capsule.h>
#include <pxr/usd/usdGeom/cone.h>
#include <pxr/usd/usdGeom/cube.h>
#include <pxr/usd/usdGeom/curves.h>
#include <pxr/usd/usdGeom/cylinder.h>
#include <pxr/usd/usdGeom/gprim.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/modelAPI.h>
#include <pxr/usd/usdGeom/plane.h>
#include <pxr/usd/usdGeom/pointBased.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/points.h>
#include <pxr/usd/usdGeom/sphere.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xformCache.h>
#include <pxr/usd/usdGeom/xformable.h>
#ifdef NATRON_SCENEDRAWBOXES_RESTORE_EMIT
#undef NATRON_SCENEDRAWBOXES_RESTORE_EMIT
#define emit
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
// A write waits for every reader, so a pass under the lock stays short.
const std::chrono::milliseconds kPassBudget(4);
const std::chrono::milliseconds kPassGap(1);
// Instances settled between checks for a dropped pass, off the lock.
const std::size_t kInstanceChunk = 1 << 16;
const std::size_t kBudgetBoxRowFloats = 12;
// In the prototype's units: a box flat on every axis has no extent to take a sliver of.
const float kFlatBoxSliver = 1e-6f;

// The scene graph's rows, so every row it lists can be boxed.
Usd_PrimFlagsPredicate
rowPredicate()
{
    return UsdTraverseInstanceProxies(UsdPrimIsActive && UsdPrimIsDefined && !UsdPrimIsAbstract);
}

// Mirrors the filter: the rule nearest a prim, its own included, decides it, and a Pass Through row
// shows itself alone.
bool
parentShown(const SceneDrawFilter::Rules& rules,
            const SdfPath& path)
{
    const SdfPath parent = path.GetParentPath();

    for (SdfPath at = parent; !at.IsEmpty(); at = at.GetParentPath()) {
        const SceneDrawFilter::Rules::const_iterator found = rules.find(at);
        if (found == rules.end()) {
            continue;
        }
        switch (found->second) {
        case SceneDrawFilter::eRuleShow:
            return true;
        case SceneDrawFilter::eRulePassThrough:
            return at == parent;
        case SceneDrawFilter::eRuleHide:
        case SceneDrawFilter::eRuleHidden:
            return false;
        }
    }

    return true;
}

bool
boxesAnything(const SceneDrawFilter::Rules& rules)
{
    for (const SceneDrawFilter::Rules::value_type& rule : rules) {
        if ((rule.second == SceneDrawFilter::eRuleHide) || (rule.second == SceneDrawFilter::eRulePassThrough)) {
            return true;
        }
    }

    return false;
}

bool
transformMightVary(const UsdPrim& prim)
{
    const UsdGeomXformable xformable(prim);

    return xformable && xformable.TransformMightBeTimeVarying();
}

// Whether anything UsdGeomBBoxCache reads for the prim's world bound may change with time. Below a
// model with an authored extentsHint the cache reads the hint alone.
bool
boundMightVary(const UsdPrim& prim)
{
    for (UsdPrim ancestor = prim.GetParent(); ancestor && !ancestor.IsPseudoRoot(); ancestor = ancestor.GetParent()) {
        if (transformMightVary(ancestor)) {
            return true;
        }
    }
    UsdPrimRange range(prim, rowPredicate());
    for (UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
        const UsdPrim& at = *it;
        const UsdGeomImageable imageable(at);
        if (!imageable) {
            continue;
        }
        if (imageable.GetVisibilityAttr().ValueMightBeTimeVarying() || transformMightVary(at)) {
            return true;
        }
        if (at.IsModel()) {
            const UsdAttribute hint = UsdGeomModelAPI(at).GetExtentsHintAttr();
            if (hint && hint.HasAuthoredValue()) {
                if (hint.ValueMightBeTimeVarying()) {
                    return true;
                }
                it.PruneChildren();
                continue;
            }
        }
        const UsdGeomBoundable boundable(at);
        if (boundable && boundable.GetExtentAttr().ValueMightBeTimeVarying()) {
            return true;
        }
        const UsdGeomPointBased pointBased(at);
        if (pointBased && pointBased.GetPointsAttr().ValueMightBeTimeVarying()) {
            return true;
        }
        const UsdGeomPointInstancer instancer(at);
        if (instancer && (instancer.GetPositionsAttr().ValueMightBeTimeVarying() || instancer.GetOrientationsAttr().ValueMightBeTimeVarying() || instancer.GetScalesAttr().ValueMightBeTimeVarying() || instancer.GetProtoIndicesAttr().ValueMightBeTimeVarying())) {
            return true;
        }
    }

    return false;
}

// The topology of a mesh or curve may change with time, and with it the faces it counts.
bool
countsMightVary(const UsdPrim& prim)
{
    UsdPrimRange range(prim, rowPredicate());
    for (const UsdPrim& at : range) {
        const UsdGeomMesh mesh(at);
        if (mesh && mesh.GetFaceVertexCountsAttr().ValueMightBeTimeVarying()) {
            return true;
        }
        const UsdGeomCurves curves(at);
        if (curves && curves.GetCurveVertexCountsAttr().ValueMightBeTimeVarying()) {
            return true;
        }
    }

    return false;
}

// Whether the viewer leaves the prim and everything below it out. A purpose it hides leaves out the
// prim alone, as a prim below may author a purpose it shows.
bool
notDrawn(const UsdPrim& prim,
         double time)
{
    const UsdGeomImageable imageable(prim);

    if (!imageable) {
        return false;
    }
    TfToken visibility;

    return imageable.GetVisibilityAttr().Get(&visibility, UsdTimeCode(time)) && (visibility == UsdGeomTokens->invisible);
}

// Empty when the prim authors none.
TfToken
authoredPurpose(const UsdPrim& prim)
{
    const UsdGeomImageable imageable(prim);

    if (!imageable) {
        return TfToken();
    }
    const UsdAttribute attribute = imageable.GetPurposeAttr();
    TfToken purpose;
    if (attribute && attribute.HasAuthoredValue() && attribute.Get(&purpose)) {
        return purpose;
    }

    return TfToken();
}

// Storm draws only the render tags it is given, so a purpose outside the four draws nothing.
bool
purposeShown(const SceneDrawBoxes::Purposes& purposes,
             const TfToken& purpose)
{
    if (purpose == UsdGeomTokens->default_) {
        return true;
    }
    if (purpose == UsdGeomTokens->proxy) {
        return purposes.proxy;
    }
    if (purpose == UsdGeomTokens->render) {
        return purposes.render;
    }
    if (purpose == UsdGeomTokens->guide) {
        return purposes.guide;
    }

    return false;
}

TfTokenVector
boundPurposes(const SceneDrawBoxes::Purposes& purposes)
{
    TfTokenVector tokens { UsdGeomTokens->default_ };

    if (purposes.proxy) {
        tokens.push_back(UsdGeomTokens->proxy);
    }
    if (purposes.render) {
        tokens.push_back(UsdGeomTokens->render);
    }
    if (purposes.guide) {
        tokens.push_back(UsdGeomTokens->guide);
    }

    return tokens;
}

/**
 * The purpose Storm draws each prim of a pre-order walk under: the prim's own authored one, else the
 * nearest authored one above it, else default. This is how Hydra flattens it
 * (pxr/imaging/hd/flattenedPurposeDataSourceProvider.cpp, from the inheritable purpose
 * pxr/usdImaging/usdImaging/dataSourcePrim.cpp gives an authored value), so a default child of a
 * render parent draws as default. UsdGeomImageable::ComputePurposeInfo() differs, as an authored
 * ancestor purpose wins there, so it is not a substitute. A point instancer's prototype resolves
 * through its own ancestors on the stage.
 */
class PurposeWalk {
public:
    explicit PurposeWalk(const UsdPrim& root)
    {
        for (UsdPrim at = root ? root.GetParent() : UsdPrim(); at && !at.IsPseudoRoot(); at = at.GetParent()) {
            const TfToken purpose = authoredPurpose(at);
            if (!purpose.IsEmpty()) {
                _authored.emplace_back(at.GetPath(), purpose);
                break;
            }
        }
    }

    TfToken enter(const UsdPrim& prim)
    {
        const SdfPath& path = prim.GetPath();

        while (!_authored.empty() && !path.HasPrefix(_authored.back().first)) {
            _authored.pop_back();
        }
        const TfToken own = authoredPurpose(prim);
        if (!own.IsEmpty()) {
            _authored.emplace_back(path, own);

            return own;
        }

        return _authored.empty() ? UsdGeomTokens->default_ : _authored.back().second;
    }

private:
    std::vector<std::pair<SdfPath, TfToken>> _authored;
};

TfToken
resolvedPurpose(const UsdPrim& prim)
{
    return PurposeWalk(prim).enter(prim);
}

// Instancers inside prototypes count this deep, and draw nothing deeper.
const int kMaxInstancerNesting = 8;

U64 subtreeFaces(const UsdPrim& root, const SceneDrawBoxes::Purposes& purposes, double time, int depth);

std::vector<U64>
prototypeFaces(const UsdGeomPointInstancer& instancer,
               const SceneDrawBoxes::Purposes& purposes,
               double time,
               int depth,
               SdfPathVector* paths)
{
    SdfPathVector targets;
    instancer.GetPrototypesRel().GetForwardedTargets(&targets);
    std::vector<U64> faces;
    faces.reserve(targets.size());
    const UsdStageWeakPtr stage = instancer.GetPrim().GetStage();
    for (const SdfPath& target : targets) {
        const UsdPrim prototype = stage->GetPrimAtPath(target);
        faces.push_back(prototype ? subtreeFaces(prototype, purposes, time, depth) : 0);
    }
    if (paths) {
        *paths = targets;
    }

    return faces;
}

U64
instancedFaces(const VtIntArray& protoIndices,
               const std::vector<bool>& mask,
               const std::vector<U64>& faces)
{
    U64 total = 0;

    for (std::size_t index = 0; index < protoIndices.size(); ++index) {
        const int prototype = protoIndices[index];
        if ((prototype < 0) || (std::size_t(prototype) >= faces.size())) {
            continue;
        }
        if (!mask.empty() && ((index >= mask.size()) || !mask[index])) {
            continue;
        }
        total += faces[prototype];
    }

    return total;
}

U64
subtreeFaces(const UsdPrim& root,
             const SceneDrawBoxes::Purposes& purposes,
             double time,
             int depth)
{
    U64 total = 0;
    UsdPrimRange range(root, rowPredicate());
    PurposeWalk walk(root);

    for (UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
        const UsdPrim& prim = *it;
        const TfToken purpose = walk.enter(prim);
        if (notDrawn(prim, time) || !prim.IsLoaded()) {
            it.PruneChildren();
            continue;
        }
        const UsdGeomPointInstancer instancer(prim);
        if (instancer) {
            it.PruneChildren();
            if (depth < kMaxInstancerNesting) {
                VtIntArray protoIndices;
                instancer.GetProtoIndicesAttr().Get(&protoIndices, UsdTimeCode(time));
                total += instancedFaces(protoIndices, instancer.ComputeMaskAtTime(UsdTimeCode(time)), prototypeFaces(instancer, purposes, time, depth + 1, nullptr));
            }
            continue;
        }
        if (prim.IsA<UsdGeomGprim>() && purposeShown(purposes, purpose)) {
            total += SceneDrawBoxes::gprimFaces(prim, time);
        }
    }

    return total;
}

enum UnitStepEnum {
    eUnitStepWalk,
    eUnitStepPrune,
    eUnitStepUnit,
    eUnitStepUnitPrune
};

typedef std::unordered_map<SdfPath, bool, SdfPath::Hash> ForcedPaths;

// Whether the nearest row at or above path in forced is forced.
bool
unitForced(const ForcedPaths& forced,
           const SdfPath& path)
{
    for (SdfPath at = path; !at.IsEmpty(); at = at.GetParentPath()) {
        const ForcedPaths::const_iterator found = forced.find(at);
        if (found != forced.end()) {
            return found->second;
        }
    }

    return false;
}

// What the units pass does at a prim whose ancestors the rules draw, purpose being the prim's as
// PurposeWalk resolves it. A rule of the prim's own decides it; without one, a Children parent
// makes it a box. An instancer is a unit whatever its purpose, as its prototypes resolve their own.
UnitStepEnum
unitStep(const SceneDrawFilter::Rules& rules,
         const SceneDrawBoxes::Purposes& purposes,
         const UsdPrim& prim,
         const TfToken& purpose,
         double time)
{
    const SdfPath& path = prim.GetPath();
    const SceneDrawFilter::Rules::const_iterator found = rules.find(path);

    if (found != rules.end()) {
        if ((found->second == SceneDrawFilter::eRuleHide) || (found->second == SceneDrawFilter::eRuleHidden)) {
            return eUnitStepPrune;
        }
    } else {
        const SceneDrawFilter::Rules::const_iterator parent = rules.find(path.GetParentPath());
        if ((parent != rules.end()) && (parent->second == SceneDrawFilter::eRulePassThrough)) {
            return eUnitStepPrune;
        }
    }
    if (notDrawn(prim, time)) {
        return eUnitStepPrune;
    }
    const bool shown = purposeShown(purposes, purpose);
    if (!prim.IsLoaded()) {
        return shown ? eUnitStepUnitPrune : eUnitStepPrune;
    }
    if (prim.IsA<UsdGeomPointInstancer>()) {
        return eUnitStepUnitPrune;
    }
    if (prim.IsA<UsdGeomGprim>()) {
        return shown ? eUnitStepUnit : eUnitStepWalk;
    }

    return eUnitStepWalk;
}

// Whether the units pass would reach a prim at path, as unitStep() decides at it and each of its
// ancestors.
bool
nativeCounted(const SceneDrawFilter::Rules& rules,
              const SdfPath& path)
{
    if (rules.empty()) {
        return true;
    }
    for (SdfPath at = path; !at.IsEmpty() && !at.IsAbsoluteRootPath(); at = at.GetParentPath()) {
        const SceneDrawFilter::Rules::const_iterator found = rules.find(at);
        if (found != rules.end()) {
            if ((found->second == SceneDrawFilter::eRuleHide) || (found->second == SceneDrawFilter::eRuleHidden)) {
                return false;
            }
            continue;
        }
        const SceneDrawFilter::Rules::const_iterator parent = rules.find(at.GetParentPath());
        if ((parent != rules.end()) && (parent->second == SceneDrawFilter::eRulePassThrough)) {
            return false;
        }
    }

    return true;
}

using DetailFaces = std::unordered_map<const GeoDetail*, U64>;

U64 detailFaces(const GeoDetail& detail, int depth, DetailFaces* known);

U64
primitiveFaces(const GeoDetail& detail,
               GeoOffset primitive,
               int depth,
               DetailFaces* known)
{
    switch (detail.primitiveType(primitive)) {
    case eGeoPrimitivePolygon:
        return 1;
    case eGeoPrimitivePolyline:
        return U64((std::max)(detail.primitiveVertices(primitive).count - 1, GeoOffset(0)));
    case eGeoPrimitivePackedGeometry: {
        if (depth >= kMaxInstancerNesting) {
            return 0;
        }
        const GeoDetailConstPtr packed = geoPackedDetail(detail, primitive);

        return packed ? detailFaces(*packed, depth + 1, known) : 0;
    }
    case eGeoPrimitivePackedUSD:
        // It moves a stage prim, which the stage's units count.
        return 0;
    }

    return 0;
}

U64
detailFaces(const GeoDetail& detail,
            int depth,
            DetailFaces* known)
{
    const DetailFaces::const_iterator found = known->find(&detail);
    if (found != known->end()) {
        return found->second;
    }
    U64 total = 0;
    const GeoIndexMap& primitives = detail.primitiveMap();
    for (GeoOffset primitive = 0; primitive < primitives.offsetSize(); ++primitive) {
        if (primitives.isLive(primitive)) {
            total += primitiveFaces(detail, primitive, depth, known);
        }
    }
    known->emplace(&detail, total);

    return total;
}

// The points a points stand-in of @p detail draws: its gprims' points, with packed copies
// flattened. A packed copy's own point is its pivot, which no gprim draws.
U64
detailPoints(const GeoDetail& detail,
             int depth,
             DetailFaces* known)
{
    const DetailFaces::const_iterator found = known->find(&detail);
    if (found != known->end()) {
        return found->second;
    }
    U64 total = U64(detail.pointCount());
    const GeoIndexMap& primitives = detail.primitiveMap();
    for (GeoOffset primitive = 0; primitive < primitives.offsetSize(); ++primitive) {
        if (!primitives.isLive(primitive) || (detail.primitiveType(primitive) != eGeoPrimitivePackedGeometry)) {
            continue;
        }
        total -= (std::min)(total, U64(1));
        if (depth < kMaxInstancerNesting) {
            if (const GeoDetailConstPtr packed = geoPackedDetail(detail, primitive)) {
                total += detailPoints(*packed, depth + 1, known);
            }
        }
    }
    known->emplace(&detail, total);

    return total;
}

// What GeoSceneIndex serves each copy at in the viewport: a hidden copy does not draw, and a copy
// drawn by a stand-in counts at the stand-in's cost, through a prototype of its own appended after
// the instancer's, bounded as the full prototype is.
void
servedAtViewportLod(const std::vector<GeoSceneIndex::ViewportLodEnum>& lods,
                    const std::vector<GeoDetailConstPtr>& packedOf,
                    DetailFaces* knownPoints,
                    SceneViewBudget::Instances* instances)
{
    const std::size_t prototypeCount = instances->prototypes.size();
    std::map<std::pair<int, int>, int> standIns;
    for (std::size_t index = 0; index < lods.size(); ++index) {
        const int k = instances->protoIndices[index];
        const GeoSceneIndex::ViewportLodEnum lod = lods[index];
        if ((k < 0) || (std::size_t(k) >= prototypeCount) || (lod == GeoSceneIndex::eViewportLodFull)) {
            continue;
        }
        if (lod == GeoSceneIndex::eViewportLodHidden) {
            if (instances->mask.empty()) {
                instances->mask.assign(lods.size(), true);
            }
            instances->mask[index] = false;
            continue;
        }
        const auto made = standIns.emplace(std::make_pair(k, int(lod)), int(instances->prototypes.size()));
        if (made.second) {
            SceneViewBudget::Prototype standIn = instances->prototypes[std::size_t(k)];
            if (lod == GeoSceneIndex::eViewportLodBox) {
                // Twelve two-point curves, each counted as one segment.
                standIn.faces = 12;
            } else if (lod == GeoSceneIndex::eViewportLodCentroid) {
                standIn.faces = 1;
            } else {
                standIn.faces = packedOf[std::size_t(k)] ? detailPoints(*packedOf[std::size_t(k)], 1, knownPoints) : 0;
            }
            instances->prototypes.push_back(standIn);
        }
        instances->protoIndices[index] = made.first->second;
    }
}

void
addInstances(const SceneViewBudget::Instances& instances,
             std::size_t begin,
             std::size_t end,
             GfRange3d* range,
             U64* faces)
{
    for (std::size_t index = begin; index < end; ++index) {
        if (!instances.draws(index)) {
            continue;
        }
        const SceneViewBudget::Prototype& prototype = instances.prototypes[std::size_t(instances.protoIndices[index])];
        *faces += prototype.faces;
        const GfMatrix4d toWorld = instances.instanceTransform(index);
        if (prototype.bounded) {
            range->UnionWith(GfBBox3d(GfRange3d(GfVec3d(prototype.min), GfVec3d(prototype.max)), toWorld).ComputeAlignedRange());
        } else {
            range->UnionWith(toWorld.Transform(GfVec3d(0.)));
        }
    }
}

void
setInstancesBound(const SceneViewBudget::Instances& instances,
                  const GfRange3d& range,
                  U64 faces,
                  SceneViewBudget::Unit* unit)
{
    unit->faces = faces;
    if (range.IsEmpty()) {
        const GfVec3f origin(instances.toWorld.ExtractTranslation());
        unit->min = origin;
        unit->max = origin;
        unit->bounded = false;
    } else {
        unit->min = GfVec3f(range.GetMin());
        unit->max = GfVec3f(range.GetMax());
        unit->bounded = true;
    }
}

template <typename T>
void
partitionValue(const GeoUsdValueMap& values,
               const SdfPath& attribute,
               T* out)
{
    const GeoUsdValueMap::const_iterator found = values.find(attribute);
    if ((found != values.end()) && found->second.IsHolding<T>()) {
        *out = found->second.UncheckedGet<T>();
    }
}

// The arrays GeoSceneIndex serves the instancer partition with, shared rather than copied, placed
// by the instancer's world transform. Each prototype is counted and bounded from the packed detail
// its first instance embeds, which its prototype root draws untransformed.
std::shared_ptr<SceneViewBudget::Instances>
nativeInstances(const GeoUsdConvert& convert,
                std::size_t partition,
                const SdfPath& prefix,
                DetailFaces* known)
{
    const SdfPath& path = convert.partitionPath(partition);
    std::shared_ptr<SceneViewBudget::Instances> instances = std::make_shared<SceneViewBudget::Instances>();
    instances->toWorld = GeoSceneIndex::convertWorld(convert, path);
    if (const std::shared_ptr<const GeoUsdValueMap> values = convert.partitionValues(partition)) {
        partitionValue(*values, path.AppendProperty(UsdGeomTokens->protoIndices), &instances->protoIndices);
        partitionValue(*values, path.AppendProperty(UsdGeomTokens->positions), &instances->positions);
        partitionValue(*values, path.AppendProperty(UsdGeomTokens->orientations), &instances->orientations);
        partitionValue(*values, path.AppendProperty(UsdGeomTokens->scales), &instances->scales);
    }
    VtValue targets;
    SdfPathVector roots;
    if (convert.field(path.AppendProperty(UsdGeomTokens->prototypes), SdfFieldKeys->TargetPaths, &targets) && targets.IsHolding<SdfPathListOp>()) {
        roots = targets.UncheckedGet<SdfPathListOp>().GetExplicitItems();
    }
    instances->prototypes.resize(roots.size());
    std::vector<bool> found(roots.size(), false);
    std::vector<GeoDetailConstPtr> packedOf(roots.size());
    std::size_t remaining = roots.size();
    const GeoDetail& detail = *convert.detail();
    const std::vector<std::size_t>& primitives = convert.partitionPrimitives(partition);
    const std::size_t count = (std::min)(primitives.size(), instances->protoIndices.size());
    for (std::size_t index = 0; (index < count) && (remaining != 0); ++index) {
        const int k = instances->protoIndices[index];
        if ((k < 0) || (std::size_t(k) >= roots.size()) || found[std::size_t(k)]) {
            continue;
        }
        found[std::size_t(k)] = true;
        --remaining;
        const GeoOffset primitive = GeoOffset(primitives[index]);
        const GeoDetailConstPtr packed = geoPackedDetail(detail, primitive);
        if (!packed) {
            continue;
        }
        packedOf[std::size_t(k)] = packed;
        SceneViewBudget::Prototype& prototype = instances->prototypes[std::size_t(k)];
        prototype.faces = detailFaces(*packed, 1, known);
        if (!packed->pointMap().empty() || !packed->primitiveMap().empty()) {
            const GeoBounds bounds = geoPackedLocalBounds(detail, primitive);
            prototype.min = GfVec3f(float(bounds.min[0]), float(bounds.min[1]), float(bounds.min[2]));
            prototype.max = GfVec3f(float(bounds.max[0]), float(bounds.max[1]), float(bounds.max[2]));
            prototype.bounded = true;
        }
    }
    for (std::size_t k = 0; k < roots.size(); ++k) {
        instances->prototypes[k].path = roots[k].ReplacePrefix(SdfPath::AbsoluteRootPath(), prefix);
    }
    const std::vector<GeoSceneIndex::ViewportLodEnum> lods = GeoSceneIndex::instanceViewportLods(convert, partition);
    if (lods.size() == instances->protoIndices.size()) {
        DetailFaces knownPoints;
        servedAtViewportLod(lods, packedOf, &knownPoints, instances.get());
    }

    return instances;
}
} // anon namespace

bool
SceneDrawBoxes::nativeUnits(const GeoUsdConvert& convert,
                            const SdfPath& prefix,
                            const SceneDrawFilter::Rules& rules,
                            const std::function<bool()>& cancelled,
                            std::vector<Unit>* units)
{
    units->clear();
    if (!convert.detail()) {
        return true;
    }
    const GeoDetail& detail = *convert.detail();
    const GeoIndexMap& primitives = detail.primitiveMap();
    DetailFaces known;
    for (std::size_t partition = 0; partition < convert.partitionCount(); ++partition) {
        if (cancelled && cancelled()) {
            return false;
        }
        const GeoUsdPrimKindEnum kind = convert.partitionKind(partition);
        if (kind == eGeoUsdPrimOverride) {
            continue;
        }
        const SdfPath& convertPath = convert.partitionPath(partition);
        Unit unit;
        unit.path = convertPath.ReplacePrefix(SdfPath::AbsoluteRootPath(), prefix);
        if (!nativeCounted(rules, unit.path)) {
            continue;
        }
        if (kind == eGeoUsdPrimInstancer) {
            std::shared_ptr<Instances> instances = nativeInstances(convert, partition, prefix, &known);
            GfRange3d range;
            U64 faces = 0;
            for (std::size_t begin = 0; begin < instances->size(); begin += kInstanceChunk) {
                if (cancelled && cancelled()) {
                    return false;
                }
                addInstances(*instances, begin, (std::min)(begin + kInstanceChunk, instances->size()), &range, &faces);
            }
            setInstancesBound(*instances, range, faces, &unit);
            unit.instances = std::move(instances);
            units->push_back(std::move(unit));
            continue;
        }
        GeoBounds bounds;
        if (GeoViewerLayer::partitionBounds(convert, partition, &bounds)) {
            unit.min = GfVec3f(float(bounds.min[0]), float(bounds.min[1]), float(bounds.min[2]));
            unit.max = GfVec3f(float(bounds.max[0]), float(bounds.max[1]), float(bounds.max[2]));
            unit.bounded = true;
        }
        if (kind == eGeoUsdPrimPoints) {
            unit.faces = convert.partitionPoints(partition).size();
        } else {
            for (const std::size_t offset : convert.partitionPrimitives(partition)) {
                const GeoOffset primitive = GeoOffset(offset);
                if ((primitive < primitives.offsetSize()) && primitives.isLive(primitive)) {
                    unit.faces += primitiveFaces(detail, primitive, 0, &known);
                }
            }
        }
        unit.mesh = (kind == eGeoUsdPrimMesh);
        units->push_back(std::move(unit));
    }

    return true;
} // SceneDrawBoxes::nativeUnits

SceneDrawBoxes::SceneDrawBoxes(const StageReader& reader,
                               const std::function<bool()>& shouldYield,
                               const std::function<void()>& published,
                               const RowLister& lister,
                               const NativeReader& native)
    : _reader(reader)
    , _shouldYield(shouldYield)
    , _published(published)
    , _lister(lister)
    , _native(native)
{
    _thread = std::thread([this]() { run(); });
}

SceneDrawBoxes::~SceneDrawBoxes()
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _quit = true;
    }
    _changed.notify_all();
    _thread.join();
    SceneTeardown::release(std::move(_list));
}

void
SceneDrawBoxes::setRules(const SceneDrawFilter::Rules& rules)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (rules == _rules) {
            return;
        }
        _rules = rules;
        ++_generation;
        ++_drawnGeneration;
        ++_contentGeneration;
        ++_editGeneration;
    }
    _changed.notify_all();
}

void
SceneDrawBoxes::setPurposes(const Purposes& purposes)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (purposes == _purposes) {
            return;
        }
        _purposes = purposes;
        ++_generation;
        ++_drawnGeneration;
        ++_contentGeneration;
        ++_editGeneration;
    }
    _changed.notify_all();
}

void
SceneDrawBoxes::setForcedRows(const ForcedRowsPtr& forced)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        const bool wasEmpty = !_forced || _forced->empty();
        const bool isEmpty = !forced || forced->empty();
        if ((wasEmpty && isEmpty) || (!wasEmpty && !isEmpty && (*_forced == *forced))) {
            return;
        }
        _forced = forced;
        ++_forcedGeneration;
        // Boxes and units do not depend on forcing: only the solve does.
        if (_budgetLive) {
            ++_budgetSerial;
            _budgetPending = true;
        }
    }
    _changed.notify_all();
}

void
SceneDrawBoxes::setTime(double time)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (time == _time) {
            return;
        }
        _time = time;
        ++_generation;
        ++_drawnGeneration;
    }
    _changed.notify_all();
}

void
SceneDrawBoxes::setStageVersion(U64 version,
                                U64 loadVersion)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if ((version == _stageVersion) && (loadVersion == _loadVersion)) {
            return;
        }
        // Hydra holds back what a load brings while a budget is in place, so a budget solved
        // before the load still stands for what is drawn.
        if (version != _stageVersion) {
            ++_drawnGeneration;
            ++_editGeneration;
        }
        _stageVersion = version;
        _loadVersion = loadVersion;
        ++_generation;
        ++_contentGeneration;
    }
    _changed.notify_all();
}

void
SceneDrawBoxes::setCounting(bool counting)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (counting == _counting) {
            return;
        }
        _counting = counting;
        ++_generation;
        ++_drawnGeneration;
        if (!counting) {
            ++_contentGeneration;
            ++_editGeneration;
            _units.reset();
        }
    }
    _changed.notify_all();
}

void
SceneDrawBoxes::setCamera(const Camera& camera)
{
    std::lock_guard<std::mutex> lock(_mutex);

    _camera = camera;
}

SceneDrawBoxes::Camera
SceneDrawBoxes::getCamera() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _camera;
}

U64
SceneDrawBoxes::requestBudget(const Camera& camera,
                              const SceneViewBudget::Settings& settings)
{
    U64 serial = 0;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        serial = ++_budgetSerial;
        _budgetPending = true;
        _budgetLive = true;
        _budgetCamera = camera;
        _budgetSettings = settings;
        _budgetRequestedAt = std::chrono::steady_clock::now();
        _camera = camera;
        if (!_counting) {
            _counting = true;
            ++_generation;
            ++_drawnGeneration;
        }
    }
    _changed.notify_all();

    return serial;
}

void
SceneDrawBoxes::cancelBudget()
{
    std::lock_guard<std::mutex> lock(_mutex);

    ++_budgetSerial;
    _budgetPending = false;
    _budgetLive = false;
}

void
SceneDrawBoxes::stopBudget()
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        ++_budgetSerial;
        _budgetPending = false;
        _budgetLive = false;
        _budget.reset();
    }
    if (_published) {
        _published();
    }
}

SceneDrawBoxes::BudgetPtr
SceneDrawBoxes::getBudget() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _budget;
}

bool
SceneDrawBoxes::waitForBudget(U64 serial,
                              std::chrono::milliseconds timeout) const
{
    std::unique_lock<std::mutex> lock(_mutex);

    return _changed.wait_for(lock, timeout, [&]() { return _budget && (_budget->serial >= serial); });
}

bool
SceneDrawBoxes::budgetDue() const
{
    return _budgetPending && _units && (_units->drawnGeneration == _drawnGeneration);
}

void
SceneDrawBoxes::solveBudget()
{
    std::shared_ptr<Budget> budget = std::make_shared<Budget>();
    BudgetPtr previous;
    ForcedRowsPtr forced;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!budgetDue()) {
            return;
        }
        _budgetPending = false;
        budget->serial = _budgetSerial;
        budget->camera = _budgetCamera;
        budget->settings = _budgetSettings;
        budget->units = _units;
        budget->requestedAt = _budgetRequestedAt;
        budget->forcedGeneration = _forcedGeneration;
        forced = _forced;
        previous = _budget;
    }
    // Hysteresis holds only against a result for the same settings and draw states: a unit a draw
    // state or load brings back has no decision of its own in the previous result to hold.
    const bool comparable = previous && previous->units && (previous->units->contentGeneration == budget->units->contentGeneration)
        && (previous->forcedGeneration == budget->forcedGeneration)
        && (previous->settings.limit == budget->settings.limit)
        && (previous->settings.countWholeScene == budget->settings.countWholeScene)
        && (previous->settings.cullDistance == budget->settings.cullDistance)
        && (previous->settings.fractionDistance == budget->settings.fractionDistance)
        && (previous->settings.fractionPercent == budget->settings.fractionPercent);
    const std::chrono::steady_clock::time_point solveStart = std::chrono::steady_clock::now();
    budget->solveStartedAt = solveStart;
    const U64 serial = budget->serial;
    const std::function<bool()> stale = [this, serial]() {
        std::lock_guard<std::mutex> lock(_mutex);

        return (serial != _budgetSerial) || _quit;
    };
    const std::vector<Unit>& solved = exemptUnits(budget->units, forced, budget->forcedGeneration);
    budget->result = SceneViewBudget::solve(solved, budget->camera, budget->settings,
                                            comparable ? previous->result : SceneViewBudget::Result(), &_solveCache, stale);
    if (!budget->result.valid && stale()) {
        if (!_quit) {
            ++_solvesDiscarded;
        }

        return;
    }
    budget->filter = SceneDrawFilter::budgetFrom(budget->result, budget->units->units);
    const std::chrono::steady_clock::time_point boxesStart = std::chrono::steady_clock::now();
    budget->solveMs = std::chrono::duration<double, std::milli>(boxesStart - solveStart).count();
    if (!buildBudgetBoxes(budget->result, budget->units->units, budget->camera, stale, &budget->budgetBoxSet, &_boxCache,
                          previous ? &previous->budgetBoxSet : nullptr)) {
        if (!_quit) {
            ++_solvesDiscarded;
        }

        return;
    }
    budget->boxUnitsPlaced = _boxCache.unitsEvaluated();
    budget->boxUnitsReused = _boxCache.unitsReused();
    budget->publishedAt = std::chrono::steady_clock::now();
    budget->boxesMs = std::chrono::duration<double, std::milli>(budget->publishedAt - boxesStart).count();
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if ((budget->serial != _budgetSerial) || _quit) {
            if (!_quit) {
                ++_solvesDiscarded;
            }

            return;
        }
        _budget = budget;
    }
    _changed.notify_all();
    if (_published) {
        _published();
    }
} // SceneDrawBoxes::solveBudget

const std::vector<SceneDrawBoxes::Unit>&
SceneDrawBoxes::exemptUnits(const UnitsPtr& units,
                            const ForcedRowsPtr& forced,
                            U64 forcedGeneration)
{
    if (!forced || forced->empty()) {
        _exemptSource.reset();
        std::vector<Unit>().swap(_exemptUnits);
        _forcedPaths.clear();
        _forcedPathsGeneration = 0;

        return units->units;
    }
    if (forcedGeneration != _forcedPathsGeneration) {
        _forcedPaths.clear();
        for (const SceneDrawStates::ForcedRows::value_type& row : *forced) {
            _forcedPaths.emplace(SdfPath(row.first), row.second);
        }
        _forcedPathsGeneration = forcedGeneration;
        _exemptSource.reset();
    }
    if (_exemptSource != units) {
        _exemptUnits = units->units;
        for (Unit& unit : _exemptUnits) {
            unit.exempt = unitForced(_forcedPaths, unit.path);
        }
        _exemptSource = units;
    }

    return _exemptUnits;
}

void
SceneDrawBoxes::relist()
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        ++_generation;
        ++_drawnGeneration;
        ++_contentGeneration;
        ++_editGeneration;
    }
    _changed.notify_all();
}

SceneDrawBoxes::ListPtr
SceneDrawBoxes::getList() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _list;
}

SceneDrawBoxes::UnitsPtr
SceneDrawBoxes::getUnits() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _units;
}

U64
SceneDrawBoxes::getCountsDiscarded() const
{
    return _countsDiscarded;
}

U64
SceneDrawBoxes::getUnitsComputed() const
{
    return _unitsComputed;
}

U64
SceneDrawBoxes::getSolvesDiscarded() const
{
    return _solvesDiscarded;
}

U64
SceneDrawBoxes::getGeneration() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _generation;
}

U64
SceneDrawBoxes::getDrawnGeneration() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _drawnGeneration;
}

bool
SceneDrawBoxes::waitForList(U64 generation,
                            std::chrono::milliseconds timeout) const
{
    std::unique_lock<std::mutex> lock(_mutex);

    return _changed.wait_for(lock, timeout, [&]() { return _list && _list->complete && (_list->generation >= generation); });
}

bool
SceneDrawBoxes::waitForUnits(U64 generation,
                             std::chrono::milliseconds timeout) const
{
    std::unique_lock<std::mutex> lock(_mutex);

    return _changed.wait_for(lock, timeout, [&]() { return _units && (_units->generation >= generation); });
}

U64
SceneDrawBoxes::gprimFaces(const UsdPrim& prim,
                           double time)
{
    const UsdTimeCode at(time);

    if (prim.IsA<UsdGeomMesh>()) {
        VtIntArray counts;
        UsdGeomMesh(prim).GetFaceVertexCountsAttr().Get(&counts, at);

        return counts.size();
    }
    if (prim.IsA<UsdGeomBasisCurves>()) {
        U64 total = 0;
        const VtIntArray counts = UsdGeomBasisCurves(prim).ComputeSegmentCounts(at);
        for (const int segments : counts) {
            total += U64((std::max)(segments, 0));
        }

        return total;
    }
    if (prim.IsA<UsdGeomCurves>()) {
        VtIntArray counts;
        UsdGeomCurves(prim).GetCurveVertexCountsAttr().Get(&counts, at);
        U64 total = 0;
        for (const int vertices : std::as_const(counts)) {
            total += U64((std::max)(vertices - 1, 0));
        }

        return total;
    }
    if (prim.IsA<UsdGeomPoints>()) {
        VtVec3fArray points;
        UsdGeomPoints(prim).GetPointsAttr().Get(&points, at);

        return points.size();
    }
    // Storm draws implicit surfaces as the meshes usdImaging's adapters generate: 10 radial
    // segments, 10 axial ones on a sphere and 4 per capsule cap.
    const U64 radial = 10;
    if (prim.IsA<UsdGeomCube>()) {
        return 6;
    }
    if (prim.IsA<UsdGeomPlane>()) {
        return 1;
    }
    if (prim.IsA<UsdGeomSphere>()) {
        return radial * 10;
    }
    if (prim.IsA<UsdGeomCylinder>()) {
        return radial * 3;
    }
    if (prim.IsA<UsdGeomCone>()) {
        return radial * 2;
    }
    if (prim.IsA<UsdGeomCapsule>()) {
        return radial * (2 * 4 + 1);
    }

    return 0;
} // SceneDrawBoxes::gprimFaces

void
SceneDrawBoxes::setOrderView(const GfMatrix4d& viewProjection,
                             int width,
                             int height)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_hasOrderView && (viewProjection == _orderViewProjection) && (width == _orderWidth) && (height == _orderHeight)) {
            return;
        }
        _hasOrderView = true;
        _orderViewProjection = viewProjection;
        _orderWidth = width;
        _orderHeight = height;
        ++_orderWanted;
    }
    _changed.notify_all();
}

SceneDrawFilter::Order
SceneDrawBoxes::getOrder() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _order;
}

bool
SceneDrawBoxes::waitForOrder(std::chrono::milliseconds timeout) const
{
    std::unique_lock<std::mutex> lock(_mutex);

    return _changed.wait_for(lock, timeout, [&]() { return _order && (_orderMade == _orderWanted); });
}

double
SceneDrawBoxes::screenArea(const Box& box,
                           const GfMatrix4d& viewProjection,
                           int width,
                           int height)
{
    if ((width <= 0) || (height <= 0) || (box.kind == eKindMarker) || (box.kind == eKindPending)) {
        return 0.;
    }
    double left = std::numeric_limits<double>::infinity();
    double right = -left;
    double bottom = left;
    double top = -left;
    int behind = 0;
    for (int corner = 0; corner < 8; ++corner) {
        const GfVec4d clip = GfVec4d((corner & 1) ? box.max[0] : box.min[0],
                                     (corner & 2) ? box.max[1] : box.min[1],
                                     (corner & 4) ? box.max[2] : box.min[2],
                                     1.)
            * viewProjection;
        if (clip[3] <= 0.) {
            ++behind;
            continue;
        }
        left = (std::min)(left, clip[0] / clip[3]);
        right = (std::max)(right, clip[0] / clip[3]);
        bottom = (std::min)(bottom, clip[1] / clip[3]);
        top = (std::max)(top, clip[1] / clip[3]);
    }
    if (behind == 8) {
        return 0.;
    }
    if (behind != 0) {
        return double(width) * double(height);
    }
    const double x = (std::min)(right, 1.) - (std::max)(left, -1.);
    const double y = (std::min)(top, 1.) - (std::max)(bottom, -1.);
    if ((x <= 0.) || (y <= 0.)) {
        return 0.;
    }

    return x * y * 0.25 * double(width) * double(height);
}

std::vector<SdfPath>
SceneDrawBoxes::nearFirst(const List& list,
                          const GfMatrix4d& viewProjection,
                          int width,
                          int height)
{
    struct Ranked {
        double area;
        double depth;
        std::size_t index;
    };
    std::vector<Ranked> ranked;
    ranked.reserve(list.boxes.size());
    for (std::size_t index = 0; index < list.boxes.size(); ++index) {
        const Box& box = list.boxes[index];
        const GfVec3d centre = (GfVec3d(box.min) + GfVec3d(box.max)) * 0.5;
        const GfVec4d clip = GfVec4d(centre[0], centre[1], centre[2], 1.) * viewProjection;
        // Clip w is the distance in front of the eye.
        const double depth = (clip[3] > 0.) ? clip[3] : std::numeric_limits<double>::infinity();
        ranked.push_back(Ranked { screenArea(box, viewProjection, width, height), depth, index });
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
        if (a.area != b.area) {
            return a.area > b.area;
        }

        return a.depth < b.depth;
    });
    std::vector<SdfPath> paths;
    paths.reserve(ranked.size());
    for (const Ranked& entry : ranked) {
        paths.push_back(list.boxes[entry.index].path);
    }

    return paths;
}

SceneDrawBoxes::List
SceneDrawBoxes::unadmitted(const List& list,
                           const std::function<bool(const SdfPath&)>& waits)
{
    List kept;
    kept.generation = list.generation;
    kept.time = list.time;
    kept.complete = list.complete;
    for (const Box& box : list.boxes) {
        if (waits(box.path)) {
            kept.boxes.push_back(box);
        }
    }

    return kept;
}

int
SceneDrawBoxes::pick(const List& list,
                     const GfMatrix4d& viewProjection,
                     int width,
                     int height,
                     const GfVec2d& pixel,
                     double markerPixels,
                     GfVec3d* point)
{
    if ((width <= 0) || (height <= 0) || list.boxes.empty()) {
        return -1;
    }
    const GfMatrix4d inverse = viewProjection.GetInverse();
    const double nx = 2. * pixel[0] / width - 1.;
    const double ny = 1. - 2. * pixel[1] / height;
    // The ray from the near plane, at t = 0, to the far plane, at t = 1.
    const GfVec3d origin = inverse.Transform(GfVec3d(nx, ny, -1.));
    const GfVec3d direction = inverse.Transform(GfVec3d(nx, ny, 1.)) - origin;
    int best = -1;
    // Normalized device depth, which grows away from the eye along any ray in either projection.
    double bestDepth = std::numeric_limits<double>::infinity();
    GfVec3d bestPoint;

    for (std::size_t index = 0; index < list.boxes.size(); ++index) {
        const Box& box = list.boxes[index];
        GfVec3d hit;
        double depth = 0.;
        if ((box.kind == eKindMarker) || (box.kind == eKindPending)) {
            const GfVec3d centre(box.min);
            const GfVec4d clip = GfVec4d(centre[0], centre[1], centre[2], 1.) * viewProjection;
            if (clip[3] <= 0.) {
                continue;
            }
            const GfVec3d ndc(clip[0] / clip[3], clip[1] / clip[3], clip[2] / clip[3]);
            if ((ndc[2] < -1.) || (ndc[2] > 1.)) {
                continue;
            }
            const double sx = (ndc[0] + 1.) * 0.5 * width;
            const double sy = (1. - ndc[1]) * 0.5 * height;
            if ((std::abs(sx - pixel[0]) > markerPixels) || (std::abs(sy - pixel[1]) > markerPixels)) {
                continue;
            }
            hit = centre;
            depth = ndc[2];
        } else {
            double enter = -std::numeric_limits<double>::infinity();
            double leave = std::numeric_limits<double>::infinity();
            bool missed = false;
            for (int axis = 0; (axis < 3) && !missed; ++axis) {
                const double low = box.min[axis];
                const double high = box.max[axis];
                if (direction[axis] == 0.) {
                    missed = (origin[axis] < low) || (origin[axis] > high);
                    continue;
                }
                double t0 = (low - origin[axis]) / direction[axis];
                double t1 = (high - origin[axis]) / direction[axis];
                if (t0 > t1) {
                    std::swap(t0, t1);
                }
                enter = std::max(enter, t0);
                leave = std::min(leave, t1);
                missed = enter > leave;
            }
            if (missed || (enter < 0.) || (enter > 1.)) {
                continue;
            }
            hit = origin + direction * enter;
            depth = viewProjection.Transform(hit)[2];
        }
        if (depth < bestDepth) {
            best = int(index);
            bestDepth = depth;
            bestPoint = hit;
        }
    }
    if ((best >= 0) && point) {
        *point = bestPoint;
    }

    return best;
} // SceneDrawBoxes::pick

namespace {
bool
bitOr(const std::vector<bool>& bits,
      std::size_t index,
      bool fallback)
{
    return (index < bits.size()) ? bits[index] : fallback;
}

// Where along the ray from origin, at t = 0, to origin + direction, at t = 1, it enters the box;
// false if it misses it or enters outside [0, 1].
bool
enterBox(const GfVec3d& origin,
         const GfVec3d& direction,
         const GfVec3f& min,
         const GfVec3f& max,
         double* t)
{
    double enter = -std::numeric_limits<double>::infinity();
    double leave = std::numeric_limits<double>::infinity();
    for (int axis = 0; axis < 3; ++axis) {
        if (direction[axis] == 0.) {
            if ((origin[axis] < min[axis]) || (origin[axis] > max[axis])) {
                return false;
            }
            continue;
        }
        double t0 = (min[axis] - origin[axis]) / direction[axis];
        double t1 = (max[axis] - origin[axis]) / direction[axis];
        if (t0 > t1) {
            std::swap(t0, t1);
        }
        enter = std::max(enter, t0);
        leave = std::min(leave, t1);
        if (enter > leave) {
            return false;
        }
    }
    if ((enter < 0.) || (enter > 1.)) {
        return false;
    }
    *t = enter;

    return true;
}

// The marker at centre's normalized device depth if it is within markerPixels of pixel on screen.
bool
hitMarker(const GfVec3d& centre,
          const GfMatrix4d& viewProjection,
          int width,
          int height,
          const GfVec2d& pixel,
          double markerPixels,
          double* depth)
{
    const GfVec4d clip = GfVec4d(centre[0], centre[1], centre[2], 1.) * viewProjection;
    if (clip[3] <= 0.) {
        return false;
    }
    const GfVec3d ndc(clip[0] / clip[3], clip[1] / clip[3], clip[2] / clip[3]);
    if ((ndc[2] < -1.) || (ndc[2] > 1.)) {
        return false;
    }
    const double sx = (ndc[0] + 1.) * 0.5 * width;
    const double sy = (1. - ndc[1]) * 0.5 * height;
    if ((std::abs(sx - pixel[0]) > markerPixels) || (std::abs(sy - pixel[1]) > markerPixels)) {
        return false;
    }
    *depth = ndc[2];

    return true;
}
} // anon namespace

namespace {
struct ClusterCell {
    int level = 0;
    std::int64_t x = 0;
    std::int64_t y = 0;
    std::int64_t z = 0;

    bool operator==(const ClusterCell& other) const
    {
        return (level == other.level) && (x == other.x) && (y == other.y) && (z == other.z);
    }
};

struct ClusterCellHash {
    std::size_t operator()(const ClusterCell& cell) const
    {
        U64 h = U64(std::uint32_t(cell.level)) * 0x9E3779B97F4A7C15ull;
        for (const std::int64_t v : { cell.x, cell.y, cell.z }) {
            h ^= U64(v) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        }

        return std::size_t(h);
    }
};

void
pushBoxRows(std::vector<float>* rows,
            const GfVec3f& min,
            const GfVec3f& size)
{
    rows->insert(rows->end(), { size[0], 0.f, 0.f, 0.f, size[1], 0.f, 0.f, 0.f, size[2], min[0], min[1], min[2] });
}

// The rows of the boxes, then of the markers, each a range when there are any.
void
pushGprimRanges(const std::vector<SceneDrawBoxes::Box>& boxes,
                std::vector<float>* rows,
                std::vector<SceneDrawBoxes::BudgetBoxRange>* ranges)
{
    for (int pass = 0; pass < 2; ++pass) {
        SceneDrawBoxes::BudgetBoxRange range;
        range.kind = SceneDrawBoxes::eBudgetBoxRangeGprims;
        range.bounded = (pass == 0);
        range.min = GfVec3f(0.f);
        range.max = range.bounded ? GfVec3f(1.f) : GfVec3f(0.f);
        range.first = rows->size() / kBudgetBoxRowFloats;
        for (const SceneDrawBoxes::Box& box : boxes) {
            if ((box.kind != SceneDrawBoxes::eKindMarker) != range.bounded) {
                continue;
            }
            pushBoxRows(rows, box.min, range.bounded ? GfVec3f(box.max - box.min) : GfVec3f(0.f));
        }
        range.count = rows->size() / kBudgetBoxRowFloats - range.first;
        if (range.count > 0) {
            ranges->push_back(range);
        }
    }
}
} // anon namespace

// About five pixels of a 1080-pixel-tall view.
const double SceneDrawBoxes::kBudgetClusterNdc = 0.01;

namespace {
// An instancer's clusters, in the order its instances first reach them, before they meet the
// clusters of the instancers before it.
struct InstancerCluster {
    ClusterCell key;
    GfVec3d low;
    GfVec3d high;
    std::size_t instance = 0;
    std::size_t prototype = 0;
    std::size_t count = 0;
};

// Of the spheres of the instances placed: the box of their centres and the range of their radii.
struct PlacedExtent {
    GfVec3d low { std::numeric_limits<double>::infinity() };
    GfVec3d high { -std::numeric_limits<double>::infinity() };
    double radiusLow = std::numeric_limits<double>::infinity();
    double radiusHigh = 0.;

    bool empty() const { return low[0] > high[0]; }

    void add(const GfVec3d& centre,
             double radius)
    {
        for (int axis = 0; axis < 3; ++axis) {
            low[axis] = (std::min)(low[axis], centre[axis]);
            high[axis] = (std::max)(high[axis], centre[axis]);
        }
        radiusLow = (std::min)(radiusLow, radius);
        radiusHigh = (std::max)(radiusHigh, radius);
    }

    void add(const PlacedExtent& other)
    {
        if (other.empty()) {
            return;
        }
        add(other.low, other.radiusLow);
        add(other.high, other.radiusHigh);
    }
};

/**
 * How a camera clusters a placement's instances of one prototype when it treats them all alike:
 * none clustered, or all clustered at one cell level. A placement made under one camera is then
 * that of any other camera with the same scale for every prototype, as the cells depend on the
 * camera through their level alone. It is kept per prototype because an instancer mixing sizes
 * has some prototypes clustered and some not at most distances.
 */
struct ClusterScale {
    bool uniform = false;
    bool clustered = false;
    int level = 0;

    bool operator==(const ClusterScale& other) const
    {
        return uniform && other.uniform && (clustered == other.clustered) && (!clustered || (level == other.level));
    }
};

struct PlacedChunk {
    // Per prototype.
    std::vector<PlacedExtent> extents;
    std::vector<InstancerCluster> clusters;
    // Of each prototype drawn apart in the chunk, in the order the chunk first reaches it.
    std::vector<std::size_t> prototypes;
    std::vector<std::vector<std::size_t>> members;
    std::size_t instanceCount = 0;
};

struct PlacedGroup {
    std::size_t prototype = 0;
    std::size_t count = 0;
};

// What an instancer adds to a build: its clusters and its groups, the group of each prototype
// first among them by its first instance.
struct Placed {
    SceneDrawBoxes::InstancesPtr instances;
    std::vector<bool> demoted;
    std::vector<bool> culled;
    std::vector<bool> kept;
    std::vector<InstancerCluster> clusters;
    std::vector<PlacedGroup> groups;
    std::size_t instanceCount = 0;
    // Per prototype.
    std::vector<PlacedExtent> extents;
    std::vector<ClusterScale> scales;
    bool fromCache = false;
    // Of a placement taken from the cache, the indices of its groups in the set that made it.
    std::vector<std::size_t> groupsAt;
    // Of a fresh one, its chunks, and per chunk group the instancer group it joins and where.
    std::vector<PlacedChunk> chunks;
    std::vector<std::vector<std::pair<std::size_t, std::size_t>>> slots;
};

std::atomic<U64> budgetBoxBuilds { 0 };

bool
sameRow(const float* a,
        const float* b)
{
    return std::memcmp(a, b, kBudgetBoxRowFloats * sizeof(float)) == 0;
}

std::size_t
rowHash(const float* row)
{
    std::uint32_t words[kBudgetBoxRowFloats];
    std::memcpy(words, row, sizeof(words));
    U64 h = 0xcbf29ce484222325ull;
    for (const std::uint32_t word : words) {
        h = (h ^ word) * 0x100000001b3ull;
    }

    return std::size_t(h ^ (h >> 29));
}

void
pushRowCopy(const SceneDrawBoxes::BudgetBoxRowCopy& copy,
            std::vector<SceneDrawBoxes::BudgetBoxRowCopy>* copies)
{
    if (!copies->empty() && (copies->back().from + copies->back().count == copy.from) && (copies->back().to + copies->back().count == copy.to)) {
        copies->back().count += copy.count;
    } else {
        copies->push_back(copy);
    }
}

// Adds to known, in order of to and none overlapping, a copy of each other row of rows that has a
// twin in previousRows. A row following a copied one is first compared with the row following
// the one it came from, so that runs stay single copies.
std::vector<SceneDrawBoxes::BudgetBoxRowCopy>
rowCopiesByContent(const std::vector<float>& previousRows,
                   const std::vector<float>& rows,
                   const std::vector<SceneDrawBoxes::BudgetBoxRowCopy>& known)
{
    const std::size_t previousCount = previousRows.size() / kBudgetBoxRowFloats;
    const std::size_t count = rows.size() / kBudgetBoxRowFloats;
    std::size_t covered = 0;
    for (const SceneDrawBoxes::BudgetBoxRowCopy& copy : known) {
        covered += copy.count;
    }
    if ((previousCount == 0) || (count == 0)) {
        return known;
    }
    if (covered >= count) {
        std::vector<SceneDrawBoxes::BudgetBoxRowCopy> copies;
        for (const SceneDrawBoxes::BudgetBoxRowCopy& copy : known) {
            pushRowCopy(copy, &copies);
        }

        return copies;
    }
    // Hashed at once, then inserted in order, so each content still maps to its first previous row.
    std::vector<std::size_t> hashes(previousCount);
    SceneViewBudget::forEachAtOnce((previousCount + kInstanceChunk - 1) / kInstanceChunk, [&](std::size_t chunk) {
        const std::size_t end = (std::min)(previousCount, (chunk + 1) * kInstanceChunk);
        for (std::size_t at = chunk * kInstanceChunk; at < end; ++at) {
            hashes[at] = rowHash(previousRows.data() + at * kBudgetBoxRowFloats);
        }
    });
    std::size_t capacity = 1;
    while (capacity < previousCount * 2) {
        capacity <<= 1;
    }
    const std::size_t mask = capacity - 1;
    // A previous row's index plus one per slot, 0 for an empty slot.
    std::vector<std::size_t> table(capacity, 0);
    const float* previous = previousRows.data();
    for (std::size_t at = 0; at < previousCount; ++at) {
        const float* row = previous + at * kBudgetBoxRowFloats;
        std::size_t slot = hashes[at] & mask;
        while ((table[slot] != 0) && !sameRow(previous + (table[slot] - 1) * kBudgetBoxRowFloats, row)) {
            slot = (slot + 1) & mask;
        }
        if (table[slot] == 0) {
            table[slot] = at + 1;
        }
    }
    const auto twin = [&](const float* row) -> std::size_t {
        std::size_t slot = rowHash(row) & mask;
        while (table[slot] != 0) {
            if (sameRow(previous + (table[slot] - 1) * kBudgetBoxRowFloats, row)) {
                return table[slot] - 1;
            }
            slot = (slot + 1) & mask;
        }

        return previousCount;
    };
    std::vector<SceneDrawBoxes::BudgetBoxRowCopy> copies;
    std::size_t next = 0;
    std::size_t at = 0;
    while (at < count) {
        if ((next < known.size()) && (known[next].to <= at)) {
            pushRowCopy(known[next], &copies);
            at = (std::max)(at, known[next].to + known[next].count);
            ++next;
            continue;
        }
        const float* row = rows.data() + at * kBudgetBoxRowFloats;
        std::size_t from = previousCount;
        if (!copies.empty() && (copies.back().to + copies.back().count == at)) {
            const std::size_t after = copies.back().from + copies.back().count;
            if ((after < previousCount) && sameRow(previous + after * kBudgetBoxRowFloats, row)) {
                from = after;
            }
        }
        if (from == previousCount) {
            from = twin(row);
        }
        if (from < previousCount) {
            SceneDrawBoxes::BudgetBoxRowCopy copy;
            copy.from = from;
            copy.to = at;
            copy.count = 1;
            pushRowCopy(copy, &copies);
        }
        ++at;
    }

    return copies;
}

// NATRON_BUDGET_BOX_REUSE=0 takes a placement from the cache under the same camera alone.
bool
budgetBoxReuse()
{
    static const bool enabled = []() {
        const char* value = std::getenv("NATRON_BUDGET_BOX_REUSE");

        return !(value && (std::strcmp(value, "0") == 0));
    }();

    return enabled;
}

void
placeInstances(const SceneDrawBoxes::Instances& instances,
               const SceneViewBudget::InstancerResult& record,
               const SceneDrawBoxes::Camera& camera,
               double focal,
               const std::function<bool()>& stopped,
               Placed* placed)
{
    const std::size_t size = instances.size();
    const SceneDrawBoxes::Instances::Spheres spheres = instances.prototypeSpheres();
    placed->chunks.assign((size + kInstanceChunk - 1) / kInstanceChunk, PlacedChunk());
    SceneViewBudget::forEachAtOnce(placed->chunks.size(), [&](std::size_t at) {
        if (stopped()) {
            return;
        }
        PlacedChunk& chunk = placed->chunks[at];
        const bool extents = budgetBoxReuse();
        if (extents) {
            chunk.extents.assign(instances.prototypes.size(), PlacedExtent());
        }
        const std::size_t begin = at * kInstanceChunk;
        const std::size_t end = (std::min)(size, begin + kInstanceChunk);
        std::unordered_map<ClusterCell, std::size_t, ClusterCellHash> cellOf;
        ClusterCell lastCell;
        std::size_t lastCellAt = 0;
        bool lastCellValid = false;
        std::vector<std::size_t> groupOf(instances.prototypes.size(), std::size_t(-1));
        for (std::size_t index = begin; index < end; ++index) {
            if (!instances.draws(index) || bitOr(record.culled, index, false)) {
                continue;
            }
            if (!bitOr(record.demoted, index, false) && bitOr(record.kept, index, true)) {
                continue;
            }
            ++chunk.instanceCount;
            const std::size_t prototype = std::size_t(instances.protoIndices[index]);
            GfVec3d centre;
            double radius = 0.;
            if (extents || (focal > 0.)) {
                instances.instanceSphere(spheres, index, &centre, &radius);
            }
            if (extents) {
                chunk.extents[prototype].add(centre, radius);
            }
            if (focal > 0.) {
                const double distance = (centre - camera.eye).GetLength();
                const double cell = SceneDrawBoxes::kBudgetClusterNdc * distance / focal;
                if ((2. * radius < cell) && (cell > 0.) && std::isfinite(cell)) {
                    ClusterCell key;
                    key.level = int(std::ceil(std::log2(cell)));
                    const double side = std::ldexp(1., key.level);
                    key.x = std::int64_t(std::floor(centre[0] / side));
                    key.y = std::int64_t(std::floor(centre[1] / side));
                    key.z = std::int64_t(std::floor(centre[2] / side));
                    const GfVec3d low = centre - GfVec3d(radius);
                    const GfVec3d high = centre + GfVec3d(radius);
                    // Instancers mostly list neighbours in a row, and tens of millions of lookups
                    // would dominate the build.
                    if (!lastCellValid || !(key == lastCell)) {
                        const auto made = cellOf.emplace(key, chunk.clusters.size());
                        if (made.second) {
                            InstancerCluster cluster;
                            cluster.key = key;
                            cluster.low = low;
                            cluster.high = high;
                            cluster.instance = index;
                            cluster.prototype = prototype;
                            chunk.clusters.push_back(cluster);
                        }
                        lastCell = key;
                        lastCellAt = made.first->second;
                        lastCellValid = true;
                    }
                    InstancerCluster& cluster = chunk.clusters[lastCellAt];
                    for (int axis = 0; axis < 3; ++axis) {
                        cluster.low[axis] = (std::min)(cluster.low[axis], low[axis]);
                        cluster.high[axis] = (std::max)(cluster.high[axis], high[axis]);
                    }
                    ++cluster.count;
                    continue;
                }
            }
            if (groupOf[prototype] == std::size_t(-1)) {
                groupOf[prototype] = chunk.prototypes.size();
                chunk.prototypes.push_back(prototype);
                chunk.members.emplace_back();
            }
            chunk.members[groupOf[prototype]].push_back(index);
        }
    });
    if (stopped()) {
        return;
    }
    // The chunks merge in order, so that every first reach is the instancer's own.
    std::unordered_map<ClusterCell, std::size_t, ClusterCellHash> cellOf;
    std::vector<std::size_t> groupOf(instances.prototypes.size(), std::size_t(-1));
    placed->slots.resize(placed->chunks.size());
    if (budgetBoxReuse()) {
        placed->extents.assign(instances.prototypes.size(), PlacedExtent());
    }
    for (std::size_t at = 0; at < placed->chunks.size(); ++at) {
        PlacedChunk& chunk = placed->chunks[at];
        placed->instanceCount += chunk.instanceCount;
        for (std::size_t prototype = 0; prototype < chunk.extents.size(); ++prototype) {
            placed->extents[prototype].add(chunk.extents[prototype]);
        }
        std::vector<PlacedExtent>().swap(chunk.extents);
        for (const InstancerCluster& cluster : chunk.clusters) {
            const auto made = cellOf.emplace(cluster.key, placed->clusters.size());
            if (made.second) {
                placed->clusters.push_back(cluster);
                continue;
            }
            InstancerCluster& into = placed->clusters[made.first->second];
            for (int axis = 0; axis < 3; ++axis) {
                into.low[axis] = (std::min)(into.low[axis], cluster.low[axis]);
                into.high[axis] = (std::max)(into.high[axis], cluster.high[axis]);
            }
            into.count += cluster.count;
        }
        std::vector<InstancerCluster>().swap(chunk.clusters);
        placed->slots[at].reserve(chunk.prototypes.size());
        for (std::size_t local = 0; local < chunk.prototypes.size(); ++local) {
            const std::size_t prototype = chunk.prototypes[local];
            if (groupOf[prototype] == std::size_t(-1)) {
                groupOf[prototype] = placed->groups.size();
                PlacedGroup group;
                group.prototype = prototype;
                placed->groups.push_back(group);
            }
            PlacedGroup& group = placed->groups[groupOf[prototype]];
            placed->slots[at].emplace_back(groupOf[prototype], group.count);
            group.count += chunk.members[local].size();
        }
    }
} // placeInstances

ClusterScale
clusterScale(const PlacedExtent& extent,
             const SceneDrawBoxes::Camera& camera,
             double focal)
{
    ClusterScale scale;
    if (extent.empty() || !(focal > 0.)) {
        scale.uniform = true;

        return scale;
    }
    double nearSquared = 0.;
    double farSquared = 0.;
    for (int axis = 0; axis < 3; ++axis) {
        const double below = extent.low[axis] - camera.eye[axis];
        const double above = camera.eye[axis] - extent.high[axis];
        const double outside = (std::max)({ 0., below, above });
        nearSquared += outside * outside;
        const double farthest = (std::max)(std::abs(below), std::abs(extent.high[axis] - camera.eye[axis]));
        farSquared += farthest * farthest;
    }
    // Widened past the rounding of each instance's own distance, which bounds alone do not follow.
    const double slack = 1e-6;
    const double cellLow = SceneDrawBoxes::kBudgetClusterNdc * std::sqrt(nearSquared) * (1. - slack) / focal;
    const double cellHigh = SceneDrawBoxes::kBudgetClusterNdc * std::sqrt(farSquared) * (1. + slack) / focal;
    if (!std::isfinite(cellHigh)) {
        return scale;
    }
    if (!(cellHigh > 0.) || (2. * extent.radiusLow * (1. - slack) >= cellHigh)) {
        scale.uniform = true;

        return scale;
    }
    if ((cellLow > 0.) && (2. * extent.radiusHigh * (1. + slack) < cellLow)) {
        const int low = int(std::ceil(std::log2(cellLow)));
        if (low == int(std::ceil(std::log2(cellHigh)))) {
            scale.uniform = true;
            scale.clustered = true;
            scale.level = low;
        }
    }

    return scale;
}

std::vector<ClusterScale>
clusterScales(const std::vector<PlacedExtent>& extents,
              const SceneDrawBoxes::Camera& camera,
              double focal)
{
    std::vector<ClusterScale> scales;

    scales.reserve(extents.size());
    for (const PlacedExtent& extent : extents) {
        scales.push_back(clusterScale(extent, camera, focal));
    }

    return scales;
}

bool
sameScales(const Placed& cached,
           const SceneDrawBoxes::Camera& camera,
           double focal)
{
    if (cached.scales.size() != cached.extents.size()) {
        return false;
    }
    for (std::size_t prototype = 0; prototype < cached.extents.size(); ++prototype) {
        if (!(cached.scales[prototype] == clusterScale(cached.extents[prototype], camera, focal))) {
            return false;
        }
    }

    return true;
}

bool
samePlacement(const Placed& cached,
              const SceneDrawBoxes::Unit& unit,
              const SceneViewBudget::InstancerResult& record)
{
    return (cached.instances == unit.instances) && (cached.demoted == record.demoted) && (cached.culled == record.culled)
        && (cached.kept == record.kept);
}
} // anon namespace

struct SceneDrawBoxes::BudgetBoxCache::Data {
    Camera camera;
    // Of the set the placements' groups are in.
    U64 build = 0;
    std::unordered_map<SdfPath, Placed, SdfPath::Hash> instancers;
    std::size_t evaluated = 0;
    std::size_t reused = 0;
    std::size_t unitsEvaluated = 0;
    std::size_t unitsReused = 0;
};

SceneDrawBoxes::BudgetBoxCache::BudgetBoxCache()
    : data(new Data())
{
}

SceneDrawBoxes::BudgetBoxCache::~BudgetBoxCache() = default;

void
SceneDrawBoxes::BudgetBoxCache::clear()
{
    data.reset(new Data());
}

std::size_t
SceneDrawBoxes::BudgetBoxCache::evaluated() const
{
    return data->evaluated;
}

std::size_t
SceneDrawBoxes::BudgetBoxCache::reused() const
{
    return data->reused;
}

std::size_t
SceneDrawBoxes::BudgetBoxCache::unitsEvaluated() const
{
    return data->unitsEvaluated;
}

std::size_t
SceneDrawBoxes::BudgetBoxCache::unitsReused() const
{
    return data->unitsReused;
}

bool
SceneDrawBoxes::buildBudgetBoxes(const SceneViewBudget::Result& result,
                                 const std::vector<Unit>& units,
                                 const Camera& camera,
                                 const std::function<bool()>& stale,
                                 BudgetBoxSet* budgetBoxSet,
                                 BudgetBoxCache* cache,
                                 const BudgetBoxSet* previous)
{
    *budgetBoxSet = BudgetBoxSet();
    if (!result.valid) {
        return true;
    }
    budgetBoxSet->build = ++budgetBoxBuilds;
    std::atomic<bool> halted { false };
    const std::function<bool()> stopped = [&]() {
        if (!halted.load(std::memory_order_relaxed) && stale()) {
            halted.store(true, std::memory_order_relaxed);
        }

        return halted.load(std::memory_order_relaxed);
    };
    std::unordered_set<SdfPath, SdfPath::Hash> hiddenInstances;
    for (const Unit& unit : units) {
        if (!unit.nativeInstance.IsEmpty() && (result.isDemoted(unit.path) || result.isCulled(unit.path))) {
            hiddenInstances.insert(unit.nativeInstance);
        }
    }
    // An instance spans about 2 r focal / d of clip space at distance d, focal being the larger of
    // the projection's x and y scales.
    double focal = 0.;
    if (camera.valid) {
        for (int column = 0; column < 2; ++column) {
            const GfMatrix4d& m = camera.viewProjection;
            focal = (std::max)(focal, GfVec3d(m[0][column], m[1][column], m[2][column]).GetLength());
        }
    }
    std::unique_ptr<BudgetBoxCache::Data> before;
    std::vector<std::pair<const Unit*, Placed>> placements;
    // A build given up leaves the cache to the set it was made for.
    const auto abandon = [&]() {
        if (cache && before) {
            for (std::pair<const Unit*, Placed>& placement : placements) {
                if (placement.second.fromCache) {
                    before->instancers[placement.first->path] = std::move(placement.second);
                }
            }
            cache->data.swap(before);
        }

        return false;
    };
    if (cache) {
        before.swap(cache->data);
        cache->data.reset(new BudgetBoxCache::Data());
        cache->data->camera = camera;
        cache->data->build = budgetBoxSet->build;
        if (!previous || (before->build != previous->build) || (!budgetBoxReuse() && !(before->camera == camera))) {
            before->instancers.clear();
        }
    }
    // The place of each group of previous in its rows, for the placements taken from the cache.
    std::vector<std::size_t> previousRow;
    if (before && !before->instancers.empty()) {
        previousRow.assign(previous->groups.size(), 0);
        for (const BudgetBoxRange& range : previous->ranges) {
            if ((range.kind == eBudgetBoxRangeGroup) && (range.at < previousRow.size())) {
                previousRow[range.at] = range.first;
            }
        }
    }
    const bool sameCamera = before && (before->camera == camera);
    std::size_t sinceCheck = 0;
    for (const Unit& unit : units) {
        if (++sinceCheck >= kInstanceChunk) {
            sinceCheck = 0;
            if (stopped()) {
                return abandon();
            }
        }
        if (unit.state != SceneViewBudget::eStateDrawn) {
            continue;
        }
        if (!unit.instances) {
            if (result.isCulled(unit.path)) {
                continue;
            }
            if (result.isDemoted(unit.path) || (!unit.nativeInstance.IsEmpty() && hiddenInstances.count(unit.nativeInstance))) {
                Box box;
                box.path = unit.path;
                box.min = unit.min;
                box.max = unit.bounded ? unit.max : unit.min;
                box.kind = unit.bounded ? eKindBox : eKindMarker;
                budgetBoxSet->boxes.push_back(box);
            }
            continue;
        }
        const auto found = result.instancers.find(unit.path);
        if (found == result.instancers.end()) {
            continue;
        }
        const SceneViewBudget::InstancerResult& record = found->second;
        Placed placed;
        if (before) {
            const auto cached = before->instancers.find(unit.path);
            if ((cached != before->instancers.end()) && samePlacement(cached->second, unit, record)
                && (sameCamera || sameScales(cached->second, camera, focal))) {
                placed = std::move(cached->second);
                placed.fromCache = true;
                before->instancers.erase(cached);
                cache->data->reused += unit.instances->size();
                ++cache->data->unitsReused;
            }
        }
        if (!placed.instances) {
            placeInstances(*unit.instances, record, camera, focal, stopped, &placed);
            if (stopped()) {
                return abandon();
            }
            placed.instances = unit.instances;
            if (cache) {
                placed.demoted = record.demoted;
                placed.culled = record.culled;
                placed.kept = record.kept;
                if (budgetBoxReuse()) {
                    placed.scales = clusterScales(placed.extents, camera, focal);
                }
                cache->data->evaluated += unit.instances->size();
                ++cache->data->unitsEvaluated;
            }
        }
        budgetBoxSet->instanceCount += placed.instanceCount;
        placements.emplace_back(&unit, std::move(placed));
    }

    // The clusters of all the instancers, a cell taken by the first instancer to reach it.
    std::unordered_map<ClusterCell, std::size_t, ClusterCellHash> cellOf;
    std::vector<GfVec3d> clusterMin;
    std::vector<GfVec3d> clusterMax;
    for (const std::pair<const Unit*, Placed>& placement : placements) {
        const Unit& unit = *placement.first;
        for (const InstancerCluster& cluster : placement.second.clusters) {
            const auto made = cellOf.emplace(cluster.key, budgetBoxSet->clusters.size());
            if (made.second) {
                BudgetBoxCluster into;
                into.instancer = unit.path;
                into.prototype = unit.instances->prototypes[cluster.prototype].path;
                into.instance = cluster.instance;
                budgetBoxSet->clusters.push_back(into);
                clusterMin.push_back(cluster.low);
                clusterMax.push_back(cluster.high);
            } else {
                const std::size_t at = made.first->second;
                for (int axis = 0; axis < 3; ++axis) {
                    clusterMin[at][axis] = (std::min)(clusterMin[at][axis], cluster.low[axis]);
                    clusterMax[at][axis] = (std::max)(clusterMax[at][axis], cluster.high[axis]);
                }
            }
            budgetBoxSet->clusters[made.first->second].count += cluster.count;
        }
    }
    if (stopped()) {
        return abandon();
    }

    // Gprim boxes, gprim markers, cluster boxes and cluster markers, then the groups.
    std::vector<BudgetBoxRange> ranges;
    std::vector<float>& rows = budgetBoxSet->rows;
    pushGprimRanges(budgetBoxSet->boxes, &rows, &ranges);
    for (int pass = 0; pass < 2; ++pass) {
        BudgetBoxRange range;
        range.kind = eBudgetBoxRangeClusters;
        range.bounded = (pass == 0);
        range.min = GfVec3f(0.f);
        range.max = range.bounded ? GfVec3f(1.f) : GfVec3f(0.f);
        range.first = rows.size() / kBudgetBoxRowFloats;
        for (std::size_t at = 0; at < budgetBoxSet->clusters.size(); ++at) {
            const GfVec3f low(clusterMin[at]);
            const GfVec3f size(clusterMax[at] - clusterMin[at]);
            if ((size != GfVec3f(0.f)) != range.bounded) {
                continue;
            }
            budgetBoxSet->clusters[at].row = rows.size() / kBudgetBoxRowFloats;
            pushBoxRows(&rows, low, size);
        }
        range.count = rows.size() / kBudgetBoxRowFloats - range.first;
        if (range.count > 0) {
            ranges.push_back(range);
        }
    }
    // Per placement, the index in budgetBoxSet->groups of its first group.
    std::vector<std::size_t> firstGroup(placements.size(), 0);
    std::size_t rowCount = rows.size() / kBudgetBoxRowFloats;
    for (std::size_t at = 0; at < placements.size(); ++at) {
        const Unit& unit = *placements[at].first;
        const Placed& placed = placements[at].second;
        firstGroup[at] = budgetBoxSet->groups.size();
        for (const PlacedGroup& placedGroup : placed.groups) {
            const auto& prototype = unit.instances->prototypes[placedGroup.prototype];
            BudgetBoxRange range;
            range.kind = eBudgetBoxRangeGroup;
            range.min = prototype.min;
            range.max = prototype.bounded ? prototype.max : range.min;
            range.bounded = prototype.bounded;
            range.at = budgetBoxSet->groups.size();
            range.first = rowCount;
            range.count = placedGroup.count;
            rowCount += placedGroup.count;
            ranges.push_back(range);
            BudgetBoxGroup group;
            group.instancer = unit.path;
            group.prototype = prototype.path;
            budgetBoxSet->groups.push_back(std::move(group));
        }
    }
    const std::size_t groupsFirst = ranges.size() - budgetBoxSet->groups.size();
    rows.resize(rowCount * kBudgetBoxRowFloats);
    // Each group's prototype box is folded into its rows, so that every range maps the unit cube and
    // one draw takes them all. A flat axis keeps a sliver of thickness, as a pick inverts the rows;
    // a box flat on every axis keeps one too, or its zero rows would draw it as a marker.
    std::vector<GfVec3f> foldMin(budgetBoxSet->groups.size());
    std::vector<GfVec3f> foldSize(budgetBoxSet->groups.size());
    for (std::size_t at = 0; at < budgetBoxSet->groups.size(); ++at) {
        BudgetBoxRange& range = ranges[groupsFirst + at];
        GfVec3f size = range.max - range.min;
        const float sliver = (std::max)((std::max)({ size[0], size[1], size[2] }) * 1e-6f, kFlatBoxSliver);
        for (int axis = 0; axis < 3; ++axis) {
            size[axis] = (std::max)(size[axis], sliver);
        }
        foldMin[at] = range.min;
        foldSize[at] = range.bounded ? size : GfVec3f(0.f);
        range.min = GfVec3f(0.f);
        range.max = range.bounded ? GfVec3f(1.f) : GfVec3f(0.f);
    }
    SceneViewBudget::forEachAtOnce(budgetBoxSet->groups.size(), [&](std::size_t at) {
        budgetBoxSet->groups[at].indices.resize(ranges[groupsFirst + at].count);
    });

    // Each piece writes its own rows and indices, so the pieces run at once.
    struct Piece {
        std::size_t placement;
        std::size_t chunk;
    };
    std::vector<Piece> pieces;
    for (std::size_t at = 0; at < placements.size(); ++at) {
        const Placed& placed = placements[at].second;
        const std::size_t count = placed.groupsAt.empty() ? placed.chunks.size() : placed.groupsAt.size();
        for (std::size_t chunk = 0; chunk < count; ++chunk) {
            pieces.push_back({ at, chunk });
        }
    }
    SceneViewBudget::forEachAtOnce(pieces.size(), [&](std::size_t at) {
        if (stopped()) {
            return;
        }
        const Piece& piece = pieces[at];
        const Placed& placed = placements[piece.placement].second;
        if (!placed.groupsAt.empty()) {
            const std::size_t into = firstGroup[piece.placement] + piece.chunk;
            const BudgetBoxGroup& from = previous->groups[placed.groupsAt[piece.chunk]];
            BudgetBoxGroup& group = budgetBoxSet->groups[into];
            std::copy(from.indices.begin(), from.indices.end(), group.indices.begin());
            const float* source = previous->rows.data() + previousRow[placed.groupsAt[piece.chunk]] * kBudgetBoxRowFloats;
            std::copy(source, source + from.indices.size() * kBudgetBoxRowFloats,
                      rows.data() + ranges[groupsFirst + into].first * kBudgetBoxRowFloats);

            return;
        }
        const Instances& instances = *placements[piece.placement].first->instances;
        const PlacedChunk& chunk = placed.chunks[piece.chunk];
        for (std::size_t local = 0; local < chunk.members.size(); ++local) {
            const std::pair<std::size_t, std::size_t>& slot = placed.slots[piece.chunk][local];
            const std::size_t into = firstGroup[piece.placement] + slot.first;
            std::size_t* indices = budgetBoxSet->groups[into].indices.data() + slot.second;
            float* row = rows.data() + (ranges[groupsFirst + into].first + slot.second) * kBudgetBoxRowFloats;
            const GfVec3d low(foldMin[into]);
            const GfVec3d size(foldSize[into]);
            for (const std::size_t index : chunk.members[local]) {
                *indices++ = index;
                const GfMatrix4d transform = instances.instanceTransform(index);
                for (int r = 0; r < 3; ++r) {
                    for (int column = 0; column < 3; ++column) {
                        *row++ = float(transform[r][column] * size[r]);
                    }
                }
                for (int column = 0; column < 3; ++column) {
                    *row++ = float(low[0] * transform[0][column] + low[1] * transform[1][column] + low[2] * transform[2][column] + transform[3][column]);
                }
            }
        }
    });
    if (stopped()) {
        return abandon();
    }
    std::vector<BudgetBoxRowCopy> groupCopies;
    for (std::size_t at = 0; at < placements.size(); ++at) {
        const Placed& placed = placements[at].second;
        for (std::size_t chunk = 0; chunk < placed.groupsAt.size(); ++chunk) {
            BudgetBoxRowCopy copy;
            copy.from = previousRow[placed.groupsAt[chunk]];
            copy.to = ranges[groupsFirst + firstGroup[at] + chunk].first;
            copy.count = previous->groups[placed.groupsAt[chunk]].indices.size();
            if (copy.count != 0) {
                pushRowCopy(copy, &groupCopies);
            }
        }
    }
    if (previous && (previous->build != 0)) {
        budgetBoxSet->rowCopies = rowCopiesByContent(previous->rows, rows, groupCopies);
    }
    if (!budgetBoxSet->rowCopies.empty()) {
        budgetBoxSet->copiedFrom = previous->build;
    }
    budgetBoxSet->ranges = std::move(ranges);
    if (cache) {
        for (std::size_t at = 0; at < placements.size(); ++at) {
            Placed& placed = placements[at].second;
            placed.fromCache = false;
            std::vector<PlacedChunk>().swap(placed.chunks);
            std::vector<std::vector<std::pair<std::size_t, std::size_t>>>().swap(placed.slots);
            placed.groupsAt.resize(placed.groups.size());
            for (std::size_t group = 0; group < placed.groups.size(); ++group) {
                placed.groupsAt[group] = firstGroup[at] + group;
            }
            cache->data->instancers[placements[at].first->path] = std::move(placed);
        }
    }

    return true;
} // SceneDrawBoxes::buildBudgetBoxes

bool
SceneDrawBoxes::rowCopiesFrom(const BudgetBoxSet& set,
                              const BudgetBoxSet* drawn)
{
    if (set.rowCopies.empty() || !drawn || (set.copiedFrom == 0) || (drawn->build != set.copiedFrom)) {
        return false;
    }
    const std::size_t sourceRows = drawn->rows.size() / kBudgetBoxRowFloats;
    const std::size_t targetRows = set.rows.size() / kBudgetBoxRowFloats;
    for (const BudgetBoxRowCopy& copy : set.rowCopies) {
        if ((copy.from + copy.count > sourceRows) || (copy.to + copy.count > targetRows)) {
            return false;
        }
    }

    return true;
}

void
SceneDrawBoxes::nextRowsToUpload(const std::vector<BudgetBoxRowCopy>& copies,
                                 std::size_t row,
                                 std::size_t rows,
                                 std::size_t* first,
                                 std::size_t* end)
{
    const auto after = [](std::size_t at, const BudgetBoxRowCopy& copy) { return at < copy.to; };
    std::vector<BudgetBoxRowCopy>::const_iterator next = std::upper_bound(copies.begin(), copies.end(), row, after);
    // Copies meeting end to end, their sources apart, take more than one step.
    while ((next != copies.begin()) && (row < (next - 1)->to + (next - 1)->count)) {
        row = (next - 1)->to + (next - 1)->count;
        next = std::upper_bound(next, copies.end(), row, after);
    }
    *first = (std::min)(row, rows);
    *end = (next == copies.end()) ? rows : (std::min)(rows, next->to);
    if (*end < *first) {
        *end = *first;
    }
}

SceneDrawBoxes::BudgetBoxSet
SceneDrawBoxes::gprimBudgetBoxes(std::vector<Box>&& boxes)
{
    BudgetBoxSet budgetBoxSet;

    budgetBoxSet.boxes = std::move(boxes);
    budgetBoxSet.rows.reserve(budgetBoxSet.boxes.size() * kBudgetBoxRowFloats);
    pushGprimRanges(budgetBoxSet.boxes, &budgetBoxSet.rows, &budgetBoxSet.ranges);

    return budgetBoxSet;
}

std::vector<SceneDrawBoxes::Box>
SceneDrawBoxes::loadedBoxes(const UsdPrim& root,
                            const SceneDrawFilter::Rules& rules,
                            const Purposes& purposes,
                            double time,
                            const std::function<bool()>& cancelled)
{
    std::vector<Box> boxes;

    if (!root || !root.IsLoaded()) {
        return boxes;
    }
    // The units pass reaches root only through the prims it walks into.
    const Usd_PrimFlagsPredicate predicate = rowPredicate();
    for (UsdPrim at = root; at && !at.IsPseudoRoot(); at = at.GetParent()) {
        if (!predicate(at) || ((at != root) && (unitStep(rules, purposes, at, resolvedPurpose(at), time) != eUnitStepWalk))) {
            return boxes;
        }
    }
    const UsdTimeCode at(time);
    UsdGeomBBoxCache bounds(at, boundPurposes(purposes), true);
    UsdGeomXformCache xforms(at);
    UsdPrimRange range(root, predicate);
    PurposeWalk walk(root);
    for (UsdPrimRange::iterator next = range.begin(); next != range.end(); ++next) {
        if (cancelled && cancelled()) {
            boxes.clear();

            return boxes;
        }
        const UsdPrim prim = *next;
        const UnitStepEnum step = unitStep(rules, purposes, prim, walk.enter(prim), time);
        if ((step == eUnitStepPrune) || (step == eUnitStepUnitPrune)) {
            next.PruneChildren();
        }
        if ((step != eUnitStepUnit) && (step != eUnitStepUnitPrune)) {
            continue;
        }
        Box box;
        box.path = prim.GetPath();
        GfRange3d world;
        if (prim.IsA<UsdGeomPointInstancer>()) {
            // Its world bound visits every instance, too long a read under the lock; an authored
            // extent bounds them all.
            VtVec3fArray extent;
            if (UsdGeomBoundable(prim).GetExtentAttr().Get(&extent, at) && (extent.size() == 2)) {
                world = GfBBox3d(GfRange3d(GfVec3d(extent[0]), GfVec3d(extent[1])), xforms.GetLocalToWorldTransform(prim)).ComputeAlignedRange();
            }
        } else {
            world = bounds.ComputeWorldBound(prim).ComputeAlignedRange();
        }
        if (world.IsEmpty()) {
            box.min = box.max = GfVec3f(xforms.GetLocalToWorldTransform(prim).ExtractTranslation());
            box.kind = eKindMarker;
        } else {
            box.min = GfVec3f(world.GetMin());
            box.max = GfVec3f(world.GetMax());
            box.kind = prim.IsLoaded() ? eKindBox : eKindUnloaded;
        }
        boxes.push_back(box);
    }

    return boxes;
} // SceneDrawBoxes::loadedBoxes

const double SceneDrawBoxes::kBudgetBoxDotPixels = 1.5;

SceneDrawBoxes::BudgetRowShowEnum
SceneDrawBoxes::budgetRowShow(const float* row,
                              const GfMatrix4d& viewProjection,
                              int width,
                              int height,
                              double markerPixels,
                              bool asMarker)
{
    const GfVec3d axes[3] = { GfVec3d(row[0], row[1], row[2]), GfVec3d(row[3], row[4], row[5]), GfVec3d(row[6], row[7], row[8]) };
    const GfVec3d origin(row[9], row[10], row[11]);
    const bool marker = asMarker || ((axes[0] == GfVec3d(0.)) && (axes[1] == GfVec3d(0.)) && (axes[2] == GfVec3d(0.)));
    const GfVec3d centre = (axes[0] + axes[1] + axes[2]) * 0.5 + origin;
    const GfVec4d middle = GfVec4d(centre[0], centre[1], centre[2], 1.) * viewProjection;
    // How far a corner can be from the centre in clip space, per clip axis.
    GfVec4d reach(0.);
    if (!marker) {
        for (const GfVec3d& axis : axes) {
            const GfVec4d along = GfVec4d(axis[0], axis[1], axis[2], 0.) * viewProjection;
            for (int at = 0; at < 4; ++at) {
                reach[at] += 0.5 * std::abs(along[at]);
            }
        }
    }
    const double pixels[2] = { double(width), double(height) };
    if (middle[3] + reach[3] <= 0.) {
        return eBudgetRowOffView;
    }
    for (int at = 0; at < 2; ++at) {
        const double arms = marker ? 2. * markerPixels / pixels[at] * middle[3] : 0.;
        if (std::abs(middle[at]) - middle[3] > reach[at] + reach[3] + arms) {
            return eBudgetRowOffView;
        }
    }
    const double nearest = middle[3] - reach[3];
    if (marker || (nearest <= 0.)) {
        return eBudgetRowWhole;
    }
    for (int at = 0; at < 2; ++at) {
        const double span = (reach[at] + std::abs(middle[at]) * reach[3] / middle[3]) / nearest * pixels[at];
        if (!(span < kBudgetBoxDotPixels)) {
            return eBudgetRowWhole;
        }
    }

    return eBudgetRowDot;
} // SceneDrawBoxes::budgetRowShow

bool
SceneDrawBoxes::pickBudgetBox(const BudgetBoxSet& budgetBoxSet,
                              const GfMatrix4d& viewProjection,
                              int width,
                              int height,
                              const GfVec2d& pixel,
                              double markerPixels,
                              bool markers,
                              BudgetBoxHit* hit)
{
    if ((width <= 0) || (height <= 0) || budgetBoxSet.empty()) {
        return false;
    }
    const GfMatrix4d inverse = viewProjection.GetInverse();
    const double nx = 2. * pixel[0] / width - 1.;
    const double ny = 1. - 2. * pixel[1] / height;
    const GfVec3d origin = inverse.Transform(GfVec3d(nx, ny, -1.));
    const GfVec3d direction = inverse.Transform(GfVec3d(nx, ny, 1.)) - origin;
    const double length = direction.GetLength();
    if (length <= 0.) {
        return false;
    }
    const GfVec3d unit = direction / length;
    double bestDepth = std::numeric_limits<double>::infinity();
    bool found = false;
    const auto offer = [&](double depth, const GfVec3d& point, const SdfPath& path, const SdfPath& instancer, bool isInstance, std::size_t instance) {
        if (depth >= bestDepth) {
            return;
        }
        bestDepth = depth;
        found = true;
        hit->path = path;
        hit->instancer = instancer;
        hit->isInstance = isInstance;
        hit->instance = instance;
        hit->point = point;
    };

    for (const Box& box : budgetBoxSet.boxes) {
        double depth = 0.;
        if (markers || (box.kind == eKindMarker)) {
            const GfVec3d centre = (GfVec3d(box.min) + GfVec3d(box.max)) * 0.5;
            if (hitMarker(centre, viewProjection, width, height, pixel, markerPixels, &depth)) {
                offer(depth, centre, box.path, SdfPath(), false, 0);
            }
            continue;
        }
        double t = 0.;
        if (enterBox(origin, direction, box.min, box.max, &t)) {
            const GfVec3d point = origin + direction * t;
            offer(viewProjection.Transform(point)[2], point, box.path, SdfPath(), false, 0);
        }
    }
    for (const BudgetBoxCluster& cluster : budgetBoxSet.clusters) {
        const float* r = &budgetBoxSet.rows[cluster.row * kBudgetBoxRowFloats];
        const GfVec3f low(r[9], r[10], r[11]);
        const GfVec3f high = low + GfVec3f(r[0], r[4], r[8]);
        double depth = 0.;
        if (markers || (high == low)) {
            const GfVec3d centre = (GfVec3d(low) + GfVec3d(high)) * 0.5;
            if (hitMarker(centre, viewProjection, width, height, pixel, markerPixels, &depth)) {
                offer(depth, centre, cluster.prototype, cluster.instancer, true, cluster.instance);
            }
            continue;
        }
        double t = 0.;
        if (enterBox(origin, direction, low, high, &t)) {
            const GfVec3d point = origin + direction * t;
            offer(viewProjection.Transform(point)[2], point, cluster.prototype, cluster.instancer, true, cluster.instance);
        }
    }
    for (const BudgetBoxRange& range : budgetBoxSet.ranges) {
        if (range.kind != eBudgetBoxRangeGroup) {
            continue;
        }
        const BudgetBoxGroup& group = budgetBoxSet.groups[range.at];
        const GfVec3d localCentre = (GfVec3d(range.min) + GfVec3d(range.max)) * 0.5;
        const double localRadius = (GfVec3d(range.max) - GfVec3d(range.min)).GetLength() * 0.5;
        const bool asMarker = markers || !range.bounded;
        for (std::size_t at = 0; at < range.count; ++at) {
            const float* r = &budgetBoxSet.rows[(range.first + at) * kBudgetBoxRowFloats];
            const GfVec3d r0(r[0], r[1], r[2]);
            const GfVec3d r1(r[3], r[4], r[5]);
            const GfVec3d r2(r[6], r[7], r[8]);
            const GfVec3d r3(r[9], r[10], r[11]);
            const GfVec3d centre = r0 * localCentre[0] + r1 * localCentre[1] + r2 * localCentre[2] + r3;
            double depth = 0.;
            if (asMarker) {
                if (hitMarker(centre, viewProjection, width, height, pixel, markerPixels, &depth)) {
                    offer(depth, centre, group.prototype, group.instancer, true, group.indices[at]);
                }
                continue;
            }
            // A bounding sphere first: most instances are far from the ray.
            const double scale = std::max({ r0.GetLength(), r1.GetLength(), r2.GetLength() });
            const GfVec3d toCentre = centre - origin;
            const GfVec3d across = toCentre - unit * GfDot(toCentre, unit);
            if (across.GetLength() > localRadius * scale) {
                continue;
            }
            const GfMatrix3d linear(r0[0], r0[1], r0[2], r1[0], r1[1], r1[2], r2[0], r2[1], r2[2]);
            double determinant = 0.;
            const GfMatrix3d toLocal = linear.GetInverse(&determinant);
            if (determinant == 0.) {
                continue;
            }
            const GfVec3d localOrigin = (origin - r3) * toLocal;
            const GfVec3d localDirection = direction * toLocal;
            double t = 0.;
            if (enterBox(localOrigin, localDirection, range.min, range.max, &t)) {
                const GfVec3d point = origin + direction * t;
                offer(viewProjection.Transform(point)[2], point, group.prototype, group.instancer, true, group.indices[at]);
            }
        }
    }

    return found;
} // SceneDrawBoxes::pickBudgetBox

std::vector<SdfPath>
SceneDrawBoxes::boxedRows(const UsdStageRefPtr& stage,
                          const SceneDrawFilter::Rules& rules)
{
    std::vector<SdfPath> rows;

    if (!stage) {
        return rows;
    }
    const Usd_PrimFlagsPredicate predicate = rowPredicate();
    for (const SceneDrawFilter::Rules::value_type& rule : rules) {
        if ((rule.second != SceneDrawFilter::eRuleHide) && (rule.second != SceneDrawFilter::eRulePassThrough)) {
            continue;
        }
        if (!rule.first.IsAbsoluteRootOrPrimPath() || !parentShown(rules, rule.first)) {
            continue;
        }
        const UsdPrim prim = stage->GetPrimAtPath(rule.first);
        if (!prim || !predicate(prim)) {
            continue;
        }
        if (rule.second == SceneDrawFilter::eRuleHide) {
            rows.push_back(rule.first);
            continue;
        }
        for (const UsdPrim& child : prim.GetFilteredChildren(predicate)) {
            if (rules.find(child.GetPath()) == rules.end()) {
                rows.push_back(child.GetPath());
            }
        }
    }

    return rows;
}

std::vector<SdfPath>
SceneDrawBoxes::standInRows(const UsdStageRefPtr& stage,
                            const SceneDrawFilter::Rules& rules,
                            bool byModel)
{
    std::vector<SdfPath> rows;

    if (!stage) {
        return rows;
    }
    if (byModel) {
        // A prim is a model only below a chain of models, so the range never leaves the model
        // hierarchy, which stays small however many prims lie below it.
        UsdPrimRange range = stage->Traverse(UsdPrimIsActive && UsdPrimIsDefined && !UsdPrimIsAbstract && UsdPrimIsModel);
        for (UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
            const SdfPath& path = it->GetPath();
            const SceneDrawFilter::Rules::const_iterator rule = rules.find(path);
            if (rule != rules.end()) {
                if (rule->second == SceneDrawFilter::eRuleHidden) {
                    it.PruneChildren();
                    continue;
                }
                if (rule->second == SceneDrawFilter::eRuleHide) {
                    it.PruneChildren();
                }
            }
            rows.push_back(path);
        }
        if (!rows.empty()) {
            return rows;
        }
    }
    const Usd_PrimFlagsPredicate predicate = rowPredicate();
    for (const SceneDrawFilter::Rules::value_type& rule : rules) {
        if ((rule.second != SceneDrawFilter::eRuleShow) && (rule.second != SceneDrawFilter::eRulePassThrough)) {
            continue;
        }
        if (!rule.first.IsPrimPath() || !parentShown(rules, rule.first)) {
            continue;
        }
        const UsdPrim prim = stage->GetPrimAtPath(rule.first);
        if (prim && predicate(prim)) {
            rows.push_back(rule.first);
        }
    }
    const std::vector<SdfPath> boxed = boxedRows(stage, rules);
    rows.insert(rows.end(), boxed.begin(), boxed.end());
    if (!rows.empty()) {
        return rows;
    }
    for (const UsdPrim& child : stage->GetPseudoRoot().GetFilteredChildren(predicate)) {
        const SceneDrawFilter::Rules::const_iterator rule = rules.find(child.GetPath());
        if ((rule == rules.end()) || (rule->second != SceneDrawFilter::eRuleHidden)) {
            rows.push_back(child.GetPath());
        }
    }

    return rows;
} // SceneDrawBoxes::standInRows

void
SceneDrawBoxes::run()
{
    for (;;) {
        Request request;
        bool due = false;
        {
            std::unique_lock<std::mutex> lock(_mutex);
            _changed.wait(lock, [this]() { return _quit || (_taken != _generation) || (_orderMade != _orderWanted) || budgetDue(); });
            if (_quit) {
                lock.unlock();
                // The destructor joins this thread on the main thread, and freeing what a large
                // stage filled these with takes seconds.
                SceneTeardown::release(std::make_tuple(std::move(_entries), std::move(_unitEntries), std::move(_bboxCache), std::move(_exemptUnits)));
                _entries.clear();
                _unitEntries.clear();
                _exemptUnits.clear();
                _bboxCache.reset();

                return;
            }
            if (budgetDue()) {
                // Before a pass: the units it would bring differ by loads alone, which stay held back
                // until the budget solved again with them in is applied.
                lock.unlock();
                solveBudget();
                continue;
            }
            if (_taken != _generation) {
                request.rules = _rules;
                request.purposes = _purposes;
                request.time = _time;
                request.generation = _generation;
                request.contentGeneration = _contentGeneration;
                request.drawnGeneration = _drawnGeneration;
                request.editGeneration = _editGeneration;
                request.counting = _counting;
                _taken = _generation;
                due = true;
            } else if (_orderMade != _orderWanted) {
                const ListPtr list = _list;
                const GfMatrix4d viewProjection = _orderViewProjection;
                const int width = _orderWidth;
                const int height = _orderHeight;
                const U64 wanted = _orderWanted;
                lock.unlock();
                SceneDrawFilter::Order order;
                if (list) {
                    order = std::make_shared<const std::vector<SdfPath>>(nearFirst(*list, viewProjection, width, height));
                }
                lock.lock();
                _order = std::move(order);
                _orderMade = wanted;
                lock.unlock();
                _changed.notify_all();
                continue;
            }
        }
        if (due) {
            compute(request);
        }
        solveBudget();
    }
}

void
SceneDrawBoxes::compute(const Request& request)
{
    if (computeBoxes(request) && request.counting) {
        countUnits(request);
    }
}

void
SceneDrawBoxes::syncStage(const UsdStageRefPtr& stage,
                          U64 version,
                          U64 loadVersion,
                          const Purposes& purposes,
                          double time)
{
    if ((get_pointer(stage) != _entriesStage) || (version != _entriesVersion) || (purposes != _entriesPurposes)) {
        _entries.clear();
        _unitEntries.clear();
        _bboxCache.reset();
        _entriesStage = get_pointer(stage);
        _entriesVersion = version;
        _entriesPurposes = purposes;
    } else if (loadVersion != _entriesLoadVersion) {
        _entries.clear();
        _bboxCache.reset();
    }
    _entriesLoadVersion = loadVersion;
    const UsdTimeCode at(time);
    if (!_bboxCache) {
        _bboxCache.reset(new UsdGeomBBoxCache(at, boundPurposes(purposes), true));
    } else if (_bboxCache->GetTime() != at) {
        _bboxCache->SetTime(at);
    }
}

namespace {
bool
unitLoaded(const UsdPrim& prim,
           const SceneDrawBoxes::Unit& unit)
{
    if (!prim.IsLoaded()) {
        return false;
    }
    if (unit.instances) {
        const UsdStageWeakPtr stage = prim.GetStage();
        for (const SceneDrawBoxes::Prototype& prototype : unit.instances->prototypes) {
            const UsdPrim at = stage->GetPrimAtPath(prototype.path);
            if (at && !at.IsLoaded()) {
                return false;
            }
        }
    }

    return true;
}
} // anon namespace

bool
SceneDrawBoxes::unitEntryLoadStale(const UsdPrim& prim,
                                   UnitEntry* entry) const
{
    if (entry->loadVersion == _entriesLoadVersion) {
        return false;
    }
    if (unitLoaded(prim, entry->unit) != entry->loaded) {
        return true;
    }
    entry->loadVersion = _entriesLoadVersion;

    return false;
}

bool
SceneDrawBoxes::followLoads(Request* request)
{
    std::lock_guard<std::mutex> lock(_mutex);

    if (_quit || (_editGeneration != request->editGeneration)) {
        return false;
    }
    if (_drawnGeneration == request->drawnGeneration) {
        request->generation = _generation;
        request->contentGeneration = _contentGeneration;
    }

    return true;
}

bool
SceneDrawBoxes::computeBoxes(const Request& taken)
{
    Request request = taken;
    std::vector<Box> boxes;

    if (!_lister && !boxesAnything(request.rules)) {
        publish(request, std::move(boxes), true);

        return true;
    }
    std::vector<SdfPath> rows;
    // Where each row without a box yet is, and which rows those are.
    std::vector<GfVec3f> origins;
    std::vector<std::size_t> unseen;
    std::unique_ptr<UsdGeomXformCache> xforms;
    std::size_t originNext = 0;
    bool listed = false;
    std::size_t next = 0;
    bool done = false;
    bool dropped = false;
    bool pendingSent = false;
    while (!done && !dropped && !_quit) {
        bool yielded = false;
        bool pendingDue = false;
        _reader([&](const UsdStageRefPtr& stage, U64 version, U64 loadVersion) {
            if (!stage) {
                rows.clear();
                boxes.clear();
                done = true;

                return;
            }
            if ((get_pointer(stage) != _entriesStage) || (version != _entriesVersion) || (loadVersion != _entriesLoadVersion)) {
                listed = false;
            }
            syncStage(stage, version, loadVersion, request.purposes, request.time);
            if (!followLoads(&request)) {
                dropped = true;

                return;
            }
            const UsdTimeCode time(request.time);
            if (!listed) {
                rows = _lister ? _lister(stage, request.rules) : boxedRows(stage, request.rules);
                boxes.clear();
                boxes.reserve(rows.size());
                next = 0;
                unseen.clear();
                for (std::size_t index = 0; index < rows.size(); ++index) {
                    if (_entries.find(rows[index]) == _entries.end()) {
                        unseen.push_back(index);
                    }
                }
                origins.assign(rows.size(), GfVec3f(0.f));
                originNext = 0;
                xforms.reset(new UsdGeomXformCache(time));
                listed = true;
            }
            const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
            const auto passOver = [&]() {
                return (_shouldYield && _shouldYield()) || (std::chrono::steady_clock::now() - start > kPassBudget);
            };
            // Transforms cost far less than bounds, so every row has a marker before any bound.
            while (originNext < unseen.size()) {
                if ((_editGeneration != request.editGeneration) || _quit) {
                    dropped = true;

                    return;
                }
                const std::size_t index = unseen[originNext];
                origins[index] = GfVec3f(xforms->GetLocalToWorldTransform(stage->GetPrimAtPath(rows[index])).ExtractTranslation());
                ++originNext;
                if (passOver()) {
                    yielded = true;

                    return;
                }
            }
            while (next < rows.size()) {
                if ((_editGeneration != request.editGeneration) || _quit) {
                    dropped = true;

                    return;
                }
                const SdfPath& row = rows[next];
                std::unordered_map<SdfPath, Entry, SdfPath::Hash>::iterator found = _entries.find(row);
                if ((found == _entries.end()) || (found->second.varying && (found->second.time != request.time))) {
                    found = _entries.insert_or_assign(row, computeEntry(stage->GetPrimAtPath(row), request.time)).first;
                }
                boxes.push_back(found->second.box);
                ++next;
                if ((next < rows.size()) && passOver()) {
                    yielded = true;
                    pendingDue = !pendingSent;

                    return;
                }
            }
            done = true;
        });
        if (pendingDue) {
            // The rows still to come keep the box they had, or show as markers until theirs.
            pendingSent = true;
            std::vector<Box> partial(boxes);
            partial.reserve(rows.size());
            for (std::size_t index = next; index < rows.size(); ++index) {
                const std::unordered_map<SdfPath, Entry, SdfPath::Hash>::const_iterator found = _entries.find(rows[index]);
                if (found != _entries.end()) {
                    partial.push_back(found->second.box);
                    continue;
                }
                Box pending;
                pending.path = rows[index];
                pending.min = origins[index];
                pending.max = origins[index];
                pending.kind = eKindPending;
                partial.push_back(pending);
            }
            publish(request, std::move(partial), false);
        }
        if (yielded) {
            // A shared_mutex taken again at once can keep a waiting writer out.
            do {
                solveBudget();
                std::this_thread::sleep_for(kPassGap);
            } while (_shouldYield && _shouldYield() && !_quit && (_editGeneration == request.editGeneration));
        }
    }
    if (!done || dropped) {
        if (_quit) {
            SceneTeardown::release(std::make_tuple(std::move(rows), std::move(boxes), std::move(origins), std::move(unseen), std::move(xforms)));
        }

        return false;
    }
    std::unordered_map<SdfPath, Entry, SdfPath::Hash> kept;
    kept.reserve(rows.size());
    for (const SdfPath& row : rows) {
        std::unordered_map<SdfPath, Entry, SdfPath::Hash>::iterator found = _entries.find(row);
        if (found != _entries.end()) {
            kept.insert(*found);
        }
    }
    _entries.swap(kept);
    publish(request, std::move(boxes), true);

    return true;
} // SceneDrawBoxes::computeBoxes

bool
SceneDrawBoxes::countUnits(const Request& taken)
{
    Request request = taken;
    std::vector<Unit> units;
    std::unique_ptr<UsdPrimRange> range;
    UsdPrimRange::iterator next;
    std::unique_ptr<PurposeWalk> walk;
    const void* passStage = nullptr;
    U64 passVersion = 0;
    U64 passLoadVersion = 0;
    NativeGeometry native;
    bool started = false;
    bool done = false;
    bool dropped = false;
    const std::chrono::steady_clock::time_point passStart = std::chrono::steady_clock::now();
    double readMs = 0.;

    while (!done && !dropped && !_quit) {
        bool yielded = false;
        const std::chrono::steady_clock::time_point readStart = std::chrono::steady_clock::now();
        _reader([&](const UsdStageRefPtr& stage, U64 version, U64 loadVersion) {
            if (!stage) {
                units.clear();
                if (_native) {
                    native = _native();
                }
                done = true;

                return;
            }
            syncStage(stage, version, loadVersion, request.purposes, request.time);
            if (!started || (get_pointer(stage) != passStage) || (version != passVersion) || (loadVersion != passLoadVersion)) {
                // The walk so far was of another stage, or of this one before an edit or load.
                range.reset(new UsdPrimRange(UsdPrimRange::Stage(stage, rowPredicate())));
                next = range->begin();
                walk.reset(new PurposeWalk(stage->GetPseudoRoot()));
                units.clear();
                passStage = get_pointer(stage);
                passVersion = version;
                passLoadVersion = loadVersion;
                started = true;
            }
            if (!followLoads(&request)) {
                dropped = true;

                return;
            }
            const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
            while (next != range->end()) {
                if ((_editGeneration != request.editGeneration) || _quit) {
                    dropped = true;

                    return;
                }
                const UsdPrim prim = *next;
                const UnitStepEnum step = unitStep(request.rules, request.purposes, prim, walk->enter(prim), request.time);
                if ((step == eUnitStepUnit) || (step == eUnitStepUnitPrune)) {
                    std::unordered_map<SdfPath, UnitEntry, SdfPath::Hash>::iterator found = _unitEntries.find(prim.GetPath());
                    if ((found == _unitEntries.end()) || (found->second.varying && (found->second.time != request.time))
                        || unitEntryLoadStale(prim, &found->second)) {
                        found = _unitEntries.insert_or_assign(prim.GetPath(), computeUnit(prim, request.purposes, request.time)).first;
                        found->second.loaded = unitLoaded(prim, found->second.unit);
                        found->second.loadVersion = _entriesLoadVersion;
                        ++_unitsComputed;
                    }
                    units.push_back(found->second.unit);
                }
                if ((step == eUnitStepPrune) || (step == eUnitStepUnitPrune)) {
                    next.PruneChildren();
                }
                ++next;
                if ((_shouldYield && _shouldYield()) || (std::chrono::steady_clock::now() - start > kPassBudget)) {
                    yielded = true;

                    return;
                }
            }
            if (_native) {
                native = _native();
            }
            done = true;
        });
        readMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - readStart).count();
        if (yielded) {
            do {
                solveBudget();
                std::this_thread::sleep_for(kPassGap);
            } while (_shouldYield && _shouldYield() && !_quit && (_editGeneration == request.editGeneration));
        }
    }
    if (!done || dropped) {
        if (!_quit) {
            ++_countsDiscarded;
        }

        return false;
    }
    for (Unit& unit : units) {
        if (!unit.instances) {
            continue;
        }
        const std::unordered_map<SdfPath, UnitEntry, SdfPath::Hash>::iterator found = _unitEntries.find(unit.path);
        if ((found == _unitEntries.end()) || !found->second.settle) {
            continue;
        }
        if (!settleInstances(request, &found->second.unit)) {
            if (!_quit) {
                ++_countsDiscarded;
            }

            return false;
        }
        found->second.settle = false;
        unit = found->second.unit;
    }
    if (native.convert) {
        if ((_nativeConvert.lock() != native.convert) || (_nativePrefix != native.prefix) || (_nativeRules != request.rules)) {
            _nativeConvert.reset();
            const std::function<bool()> cancelled = [this, &request]() { return _quit || (_editGeneration != request.editGeneration); };
            if (!nativeUnits(*native.convert, native.prefix, request.rules, cancelled, &_nativeUnits)) {
                _nativeUnits.clear();
                if (!_quit) {
                    ++_countsDiscarded;
                }

                return false;
            }
            _nativeConvert = native.convert;
            _nativePrefix = native.prefix;
            _nativeRules = request.rules;
        }
        units.insert(units.end(), _nativeUnits.begin(), _nativeUnits.end());
    }
    const std::size_t nativeCount = native.convert ? _nativeUnits.size() : 0;
    publishUnits(request, std::move(units), nativeCount, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - passStart).count(), readMs);

    return true;
} // SceneDrawBoxes::countUnits

SceneDrawBoxes::UnitEntry
SceneDrawBoxes::computeUnit(const UsdPrim& prim,
                            const Purposes& purposes,
                            double time)
{
    UnitEntry entry;
    const UsdGeomPointInstancer instancer(prim);

    // A PointInstancer's world bound visits every instance, too long a read to hold the lock for
    // with millions of them: settleInstances() takes it from the arrays read here, off the lock.
    if (instancer && prim.IsLoaded()) {
        entry.time = time;
        entry.unit.path = prim.GetPath();
        entry.varying = boundMightVary(prim) || countsMightVary(prim);
        entry.settle = true;
        readInstances(instancer, purposes, time, &entry);

        return entry;
    }
    const Entry bound = computeEntry(prim, time);

    entry.time = time;
    entry.unit.path = bound.box.path;
    entry.unit.min = bound.box.min;
    entry.unit.max = bound.box.max;
    entry.unit.bounded = (bound.box.kind != eKindMarker);
    if (!prim.IsLoaded()) {
        // An unloaded payload draws nothing, so it counts no faces.
        entry.unit.state = SceneViewBudget::eStateUnloaded;
        entry.varying = bound.varying;

        return entry;
    }
    entry.varying = bound.varying || countsMightVary(prim);
    entry.unit.faces = gprimFaces(prim, time);
    entry.unit.mesh = prim.IsA<UsdGeomMesh>();
    if (prim.IsInstanceProxy()) {
        for (UsdPrim at = prim.GetParent(); at; at = at.GetParent()) {
            if (at.IsInstance()) {
                entry.unit.nativeInstance = at.GetPath();
                break;
            }
        }
    }

    return entry;
} // SceneDrawBoxes::computeUnit

void
SceneDrawBoxes::readInstances(const UsdGeomPointInstancer& instancer,
                              const Purposes& purposes,
                              double time,
                              UnitEntry* entry)
{
    const UsdPrim prim = instancer.GetPrim();
    const UsdTimeCode at(time);
    std::shared_ptr<Instances> instances = std::make_shared<Instances>();
    UsdGeomXformCache xforms(at);
    instances->toWorld = xforms.GetLocalToWorldTransform(prim);
    instancer.GetProtoIndicesAttr().Get(&instances->protoIndices, at);
    instancer.GetPositionsAttr().Get(&instances->positions, at);
    instancer.GetOrientationsAttr().Get(&instances->orientations, at);
    instancer.GetOrientationsfAttr().Get(&instances->orientationsf, at);
    instancer.GetScalesAttr().Get(&instances->scales, at);
    instances->mask = instancer.ComputeMaskAtTime(at);
    SdfPathVector paths;
    const std::vector<U64> faces = prototypeFaces(instancer, purposes, time, 1, &paths);
    const UsdStageWeakPtr stage = prim.GetStage();
    instances->prototypes.reserve(paths.size());
    for (std::size_t index = 0; index < paths.size(); ++index) {
        Prototype prototype;
        prototype.path = paths[index];
        prototype.faces = faces[index];
        const UsdPrim prototypePrim = stage->GetPrimAtPath(paths[index]);
        if (prototypePrim) {
            entry->varying = entry->varying || boundMightVary(prototypePrim) || countsMightVary(prototypePrim);
            GfBBox3d box = _bboxCache->ComputeUntransformedBound(prototypePrim);
            GfMatrix4d local(1.);
            bool resets = false;
            const UsdGeomXformable xformable(prototypePrim);
            if (xformable && xformable.GetLocalTransformation(&local, &resets, at)) {
                box.Transform(local);
            }
            const GfRange3d range = box.ComputeAlignedRange();
            if (!range.IsEmpty()) {
                prototype.min = GfVec3f(range.GetMin());
                prototype.max = GfVec3f(range.GetMax());
                prototype.bounded = true;
            }
        }
        instances->prototypes.push_back(prototype);
    }
    entry->unit.instances = instances;
} // SceneDrawBoxes::readInstances

bool
SceneDrawBoxes::settleInstances(const Request& request,
                                Unit* unit)
{
    const Instances& instances = *unit->instances;
    const std::size_t size = instances.size();
    GfRange3d range;
    U64 faces = 0;

    for (std::size_t begin = 0; begin < size; begin += kInstanceChunk) {
        if ((_editGeneration != request.editGeneration) || _quit) {
            return false;
        }
        solveBudget();
        addInstances(instances, begin, (std::min)(begin + kInstanceChunk, size), &range, &faces);
    }
    setInstancesBound(instances, range, faces, unit);

    return true;
} // SceneDrawBoxes::settleInstances

SceneDrawBoxes::Entry
SceneDrawBoxes::computeEntry(const UsdPrim& prim,
                             double time)
{
    Entry entry;

    entry.time = time;
    entry.box.path = prim.GetPath();
    entry.varying = boundMightVary(prim);
    const GfRange3d range = _bboxCache->ComputeWorldBound(prim).ComputeAlignedRange();
    if (range.IsEmpty()) {
        UsdGeomXformCache xforms((UsdTimeCode(time)));
        const GfVec3f origin(xforms.GetLocalToWorldTransform(prim).ExtractTranslation());
        entry.box.min = origin;
        entry.box.max = origin;
        entry.box.kind = eKindMarker;
    } else {
        entry.box.min = GfVec3f(range.GetMin());
        entry.box.max = GfVec3f(range.GetMax());
        entry.box.kind = prim.IsLoaded() ? eKindBox : eKindUnloaded;
    }

    return entry;
}

void
SceneDrawBoxes::publish(const Request& request,
                        std::vector<Box>&& boxes,
                        bool complete)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (request.editGeneration != _editGeneration) {
            return;
        }
        std::shared_ptr<List> list = std::make_shared<List>();
        list->generation = request.generation;
        list->time = request.time;
        list->complete = complete;
        list->boxes = std::move(boxes);
        _list = list;
        if (_hasOrderView) {
            ++_orderWanted;
        }
    }
    _changed.notify_all();
    if (_published) {
        _published();
    }
}

void
SceneDrawBoxes::publishUnits(const Request& request,
                             std::vector<Unit>&& units,
                             std::size_t nativeCount,
                             double countMs,
                             double countReadMs)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if ((request.editGeneration != _editGeneration) || !_counting) {
            ++_countsDiscarded;

            return;
        }
        std::shared_ptr<Units> published = std::make_shared<Units>();
        published->generation = request.generation;
        published->contentGeneration = request.contentGeneration;
        published->drawnGeneration = request.drawnGeneration;
        published->time = request.time;
        published->units = std::move(units);
        published->nativeCount = nativeCount;
        published->countMs = countMs;
        published->countReadMs = countReadMs;
        _units = published;
        if (_budgetLive) {
            ++_budgetSerial;
            _budgetPending = true;
        }
    }
    _changed.notify_all();
    if (_published) {
        _published();
    }
}

NATRON_NAMESPACE_EXIT
