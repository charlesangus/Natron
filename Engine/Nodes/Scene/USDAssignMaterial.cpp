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

#include "USDAssignMaterial.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDVolumeMaterial.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kMaxPathsNamed = 3;

struct RootMatches {
    PXR_NS::SdfPath root;
    std::vector<PXR_NS::SdfPath> paths;
    // Native instance roots below the paths whose upstream direct binding is kept.
    std::vector<PXR_NS::SdfPath> excludes;
    std::vector<PXR_NS::TfToken> existingBindings;
};

// A native instance root that gets a direct binding: Storm carries no collection binding from an
// ancestor onto the prims of a native instance.
struct InstanceBinding {
    PXR_NS::SdfPath root;
    // Matches below the root: the binding reaches the whole instance, not only them.
    std::vector<PXR_NS::SdfPath> narrowMatches;
    bool wholeInstanceMatched = false;
    bool alreadyBound = false;
};

// A matched GeomSubset, bound through the root's collection like any match. Renderers read the materials of a mesh's
// faces only from its subsets in the materialBind family, so the subset joins it.
struct SubsetBinding {
    PXR_NS::SdfPath path;
    // Authored on the mesh only when it has no materialBind family type of its own; empty leaves it as it is.
    PXR_NS::TfToken familyType;
};

// The outermost instance: a nested instance is itself an instance proxy, which USD cannot author on.
PXR_NS::SdfPath
getInstanceRoot(const PXR_NS::UsdPrim& prim)
{
    PXR_NS::UsdPrim current = prim;

    while (current && current.IsInstanceProxy()) {
        current = current.GetParent();
    }

    return (current && current.IsInstance()) ? current.GetPath() : PXR_NS::SdfPath();
}

// Sorted, a path's descendants follow it directly, so a walk of each path not under the last walked
// one reaches every prim once.
std::vector<PXR_NS::SdfPath>
getOutermostPaths(std::vector<PXR_NS::SdfPath> paths)
{
    std::sort(paths.begin(), paths.end());
    std::vector<PXR_NS::SdfPath> outermost;
    for (const PXR_NS::SdfPath& path : paths) {
        if (outermost.empty() || !path.HasPrefix(outermost.back())) {
            outermost.push_back(path);
        }
    }

    return outermost;
}

struct PlacedPrim {
    PXR_NS::SdfPath path;
    std::map<double, PXR_NS::GfMatrix4d> matrices;
    bool animated = false;
    // Empty unless its points move or are skinned.
    PXR_NS::VtVec3fArray referencePoints;
    U64 referenceDigest = 0;
};

// What a projection in Geometry space takes from the prims it is assigned to.
struct ProjectionPlacement {
    std::vector<PlacedPrim> prims;
    bool animated = false;
    // Native instance roots with prims inside that deform, or sit away from the root. The frame is
    // authored once, on the root, so they take it rigidly; a reference primvar there would be one
    // value for every instance of the prototype.
    std::vector<PXR_NS::SdfPath> instanceRigid;
    std::vector<PXR_NS::SdfPath> instanceOffsets;
    std::string pointInstanced;
    std::string topologyChanges;
    std::string cannotSkin;
    // Prims whose placement already differs under another projection at the same hold.
    std::vector<PXR_NS::SdfPath> clashes;
};

void
appendPath(const PXR_NS::SdfPath& path,
           std::string* list)
{
    *list += (list->empty() ? "" : ", ") + path.GetString();
}

// Prototypes need not lie below their instancer, so only its relationship says which prims they are.
PXR_NS::SdfPathSet
getPointInstancerPrototypes(const PXR_NS::UsdStageRefPtr& stage)
{
    PXR_NS::SdfPathSet prototypes;

    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
            PXR_NS::SdfPathVector targets;
            PXR_NS::UsdGeomPointInstancer(prim).GetPrototypesRel().GetForwardedTargets(&targets);
            prototypes.insert(targets.begin(), targets.end());
        }
    }

    return prototypes;
}

std::string
joinNames(const std::vector<std::string>& names)
{
    std::string joined;
    for (const std::string& name : names) {
        joined += (joined.empty() ? std::string() : std::string(", ")) + name;
    }

    return joined;
}

// Whether the USDVolumeMaterial's Storm shader at materialPath gives off no light at any time.
bool
isEmissionOff(const PXR_NS::UsdStageRefPtr& materialStage,
              const PXR_NS::SdfPath& materialPath)
{
    const PXR_NS::UsdShadeShader shader(materialStage->GetPrimAtPath(materialPath.AppendChild(PXR_NS::TfToken(kUSDVolumeMaterialStormShader))));
    const PXR_NS::UsdShadeInput input = shader ? shader.GetInput(PXR_NS::TfToken("emissionStrength")) : PXR_NS::UsdShadeInput();
    float strength = 0.f;

    return input && !input.GetAttr().ValueMightBeTimeVarying() && input.Get(&strength) && (strength == 0.f);
}

// The grid names a USDVolumeMaterial's Storm field readers name, the shaders it authors beside
// its Cycles and MoonRay ones, leaving out the emission grid while the material gives off no
// light; empty when the prim holds none. The second and scatter emission readers name the density
// grid while their fields are empty.
std::vector<std::string>
getMaterialGridNames(const PXR_NS::UsdStageRefPtr& materialStage,
                     const PXR_NS::SdfPath& materialPath)
{
    std::vector<std::string> names;
    std::vector<const char*> readers { kUSDVolumeMaterialStormDensityField, kUSDVolumeMaterialStormSecondEmissionGrid, kUSDVolumeMaterialStormScatterEmissionGrid };
    if (!isEmissionOff(materialStage, materialPath)) {
        readers.push_back(kUSDVolumeMaterialStormEmissionField);
    }
    for (const char* reader : readers) {
        const PXR_NS::UsdShadeShader shader(materialStage->GetPrimAtPath(materialPath.AppendChild(PXR_NS::TfToken(reader))));
        const PXR_NS::UsdShadeInput input = shader ? shader.GetInput(PXR_NS::TfToken("fieldname")) : PXR_NS::UsdShadeInput();
        PXR_NS::TfToken name;
        if (input && input.Get(&name) && !name.IsEmpty() && (std::find(names.begin(), names.end(), name.GetString()) == names.end())) {
            names.push_back(name.GetString());
        }
    }

    return names;
}

struct VolumeMissingGrids {
    PXR_NS::SdfPath volume;
    std::vector<std::string> missing;
    std::vector<std::string> bound;
};

// The Volume prims at or under paths, each with the field:<name> relationships it binds.
std::vector<VolumeMissingGrids>
findVolumes(const PXR_NS::UsdStageRefPtr& sceneStage,
            const std::vector<PXR_NS::SdfPath>& paths)
{
    std::vector<VolumeMissingGrids> found;
    for (const PXR_NS::SdfPath& path : getOutermostPaths(paths)) {
        PXR_NS::UsdPrimRange range(sceneStage->GetPrimAtPath(path));
        for (const PXR_NS::UsdPrim& prim : range) {
            if (prim.GetTypeName() != PXR_NS::TfToken("Volume")) {
                continue;
            }
            VolumeMissingGrids entry;
            entry.volume = prim.GetPath();
            for (const PXR_NS::UsdProperty& property : prim.GetPropertiesInNamespace(PXR_NS::TfToken("field"))) {
                entry.bound.push_back(property.GetBaseName().GetString());
            }
            found.push_back(entry);
        }
    }

    return found;
}

// The volumes among volumes that lack a grid in gridNames, each with the grids it lacks.
std::vector<VolumeMissingGrids>
findVolumesMissingGrids(const std::vector<VolumeMissingGrids>& volumes,
                        const std::vector<std::string>& gridNames)
{
    std::vector<VolumeMissingGrids> found;
    for (VolumeMissingGrids entry : volumes) {
        for (const std::string& name : gridNames) {
            if (std::find(entry.bound.begin(), entry.bound.end(), name) == entry.bound.end()) {
                entry.missing.push_back(name);
            }
        }
        if (!entry.missing.empty()) {
            found.push_back(entry);
        }
    }

    return found;
}

bool
isUnderAny(const PXR_NS::SdfPath& path,
           const PXR_NS::SdfPathSet& roots)
{
    if (roots.empty()) {
        return false;
    }
    for (PXR_NS::SdfPath ancestor = path; !ancestor.IsAbsoluteRootPath() && !ancestor.IsEmpty(); ancestor = ancestor.GetParentPath()) {
        if (roots.count(ancestor)) {
            return true;
        }
    }

    return false;
}

// Reads of one placement can part by a few float rounding steps, which grow with the coordinate.
bool
isSamePlacementValue(double a,
                     double b)
{
    return std::abs(a - b) <= 1e-6 * std::max({ 1., std::abs(a), std::abs(b) });
}

// A different material reading the primvar is what marks a different projection. This node's own
// layer is never in the scene it reads, so re-evaluating it finds nothing of its own; and one
// projection assigned twice is one material, which the later values place correctly.
bool
isBoundToAnotherProjection(const PXR_NS::UsdPrim& prim,
                           const SceneGeometryProjection& projection,
                           const std::string& materialPath)
{
    const PXR_NS::UsdShadeMaterialBindingAPI binding(prim);

    for (const PXR_NS::TfToken& purpose : { PXR_NS::UsdShadeTokens->allPurpose, PXR_NS::UsdShadeTokens->full, PXR_NS::UsdShadeTokens->preview }) {
        const PXR_NS::UsdShadeMaterial material = binding.ComputeBoundMaterial(purpose);
        SceneGeometryProjection bound;
        if (material && (material.GetPath().GetString() != materialPath) && SceneNodeAuthoring::readGeometryProjection(material.GetPrim(), &bound) && (bound.framePrimvar == projection.framePrimvar)) {
            return true;
        }
    }

    return false;
}

bool
clashesWithAnotherProjection(const PXR_NS::UsdPrim& prim,
                             const PlacedPrim& placed,
                             const SceneGeometryProjection& projection,
                             const std::string& materialPath)
{
    const PXR_NS::UsdGeomPrimvarsAPI primvars(prim);
    const PXR_NS::UsdAttribute frame = primvars.GetPrimvar(PXR_NS::TfToken(projection.framePrimvar)).GetAttr();
    const PXR_NS::UsdAttribute reference = (projection.referencePrimvar.empty() || placed.referencePoints.empty())
        ? PXR_NS::UsdAttribute()
        : primvars.GetPrimvar(PXR_NS::TfToken(projection.referencePrimvar)).GetAttr();
    const bool hasFrame = frame && frame.HasAuthoredValue();
    const bool hasReference = reference && reference.HasAuthoredValue();
    if ((!hasFrame && !hasReference) || !isBoundToAnotherProjection(prim, projection, materialPath)) {
        return false;
    }

    PXR_NS::GfMatrix4d matrix;
    if (hasFrame && !placed.matrices.empty() && frame.Get(&matrix)) {
        const double* const existing = matrix.data();
        const double* const placing = placed.matrices.begin()->second.data();
        for (int i = 0; i < 16; ++i) {
            if (!isSamePlacementValue(existing[i], placing[i])) {
                return true;
            }
        }
    }
    PXR_NS::VtVec3fArray points;
    if (hasReference && reference.Get(&points)) {
        if (points.size() != placed.referencePoints.size()) {
            return true;
        }
        const PXR_NS::GfVec3f* const existing = points.cdata();
        const PXR_NS::GfVec3f* const placing = placed.referencePoints.cdata();
        for (std::size_t i = 0; i < points.size(); ++i) {
            for (int axis = 0; axis < 3; ++axis) {
                if (!isSamePlacementValue(existing[i][axis], placing[i][axis])) {
                    return true;
                }
            }
        }
    }

    return false;
} // clashesWithAnotherProjection

// placedGprims already are the gprims whose material changed, so unlike roots they are not
// walked for the gprims below them.
ProjectionPlacement
readProjectionPlacement(const PXR_NS::UsdStageRefPtr& stage,
                        const std::vector<RootMatches>& roots,
                        const std::vector<InstanceBinding>& instances,
                        const std::vector<PXR_NS::SdfPath>& placedGprims,
                        const PXR_NS::SdfPathSet& prototypes,
                        const SceneGeometryProjection& projection,
                        const std::string& materialPath,
                        const ScenePayload& scene,
                        const SceneLayerEdit& range,
                        double framesPerSecond)
{
    ProjectionPlacement placement;
    std::vector<PXR_NS::UsdPrim> gprims;
    std::vector<PXR_NS::SdfPath> matched;
    for (const RootMatches& matches : roots) {
        matched.insert(matched.end(), matches.paths.begin(), matches.paths.end());
    }
    for (const PXR_NS::SdfPath& path : getOutermostPaths(matched)) {
        PXR_NS::UsdPrimRange range(stage->GetPrimAtPath(path));
        for (PXR_NS::UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
            // Every instance below a match is noted with the instances, which place it through its
            // root, or keep its upstream binding and take no frame.
            if (it->IsInstance()) {
                it.PruneChildren();
                continue;
            }
            if (!it->IsA<PXR_NS::UsdGeomGprim>()) {
                continue;
            }
            if (isUnderAny(it->GetPath(), prototypes)) {
                appendPath(it->GetPath(), &placement.pointInstanced);
            }
            gprims.push_back(*it);
        }
    }
    for (const PXR_NS::SdfPath& path : placedGprims) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim) {
            continue;
        }
        if (isUnderAny(path, prototypes)) {
            appendPath(path, &placement.pointInstanced);
        }
        gprims.push_back(prim);
    }

    const auto cacheAt = [&scene, framesPerSecond](double frame) {
        return PXR_NS::UsdGeomXformCache(PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(scene, frame, framesPerSecond)));
    };
    const double fixedFrame = projection.held ? projection.holdFrame : range.firstFrame;
    PXR_NS::UsdGeomXformCache fixedCache = cacheAt(fixedFrame);
    SceneReferenceContext referenceContext;
    referenceContext.holdTime = SceneOps::frameToTimeCode(scene, fixedFrame, framesPerSecond);
    referenceContext.firstTime = SceneOps::frameToTimeCode(scene, range.firstFrame, framesPerSecond);
    referenceContext.lastTime = SceneOps::frameToTimeCode(scene, range.lastFrame, framesPerSecond);
    const PXR_NS::GfMatrix4d identity(1.);
    for (const InstanceBinding& instance : instances) {
        const PXR_NS::UsdPrim root = stage->GetPrimAtPath(instance.root);
        if (instance.alreadyBound || !root) {
            continue;
        }
        gprims.push_back(root);
        const PXR_NS::GfMatrix4d rootInverse = fixedCache.GetLocalToWorldTransform(root).GetInverse();
        bool offsetFromRoot = false;
        // Points that move, change topology or cannot be skinned all need a reference primvar of
        // their own, which one shared by every instance cannot be.
        bool deforms = false;
        const bool checkDeforms = !projection.referencePrimvar.empty();
        for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(root, PXR_NS::UsdTraverseInstanceProxies())) {
            if (offsetFromRoot && (deforms || !checkDeforms)) {
                break;
            }
            if (!prim.IsInstanceProxy() || !prim.IsA<PXR_NS::UsdGeomGprim>()) {
                continue;
            }
            if (!offsetFromRoot) {
                const PXR_NS::GfMatrix4d offset = fixedCache.GetLocalToWorldTransform(prim) * rootInverse;
                for (int i = 0; i < 16; ++i) {
                    offsetFromRoot = offsetFromRoot || !isSamePlacementValue(offset.data()[i], identity.data()[i]);
                }
            }
            if (checkDeforms && !deforms) {
                deforms = SceneNodeAuthoring::readReferencePoints(prim, &referenceContext, &fixedCache).status != SceneReferencePoints::eStatusStill;
            }
        }
        if (offsetFromRoot) {
            placement.instanceOffsets.push_back(instance.root);
        }
        if (deforms) {
            placement.instanceRigid.push_back(instance.root);
        }
    }
    for (const PXR_NS::UsdPrim& prim : gprims) {
        PlacedPrim placed;
        placed.path = prim.GetPath();
        placed.animated = !projection.held && SceneProjectionCameras::transformMightVary(prim);
        if (placed.animated) {
            placement.animated = true;
        } else {
            placed.matrices[fixedFrame] = fixedCache.GetLocalToWorldTransform(prim);
        }
        if (!projection.referencePrimvar.empty()) {
            const SceneReferencePoints reference = SceneNodeAuthoring::readReferencePoints(prim, &referenceContext, &fixedCache);
            if (reference.status == SceneReferencePoints::eStatusRead) {
                placed.referencePoints = reference.points;
                ContentHasher hasher;
                hasher.appendBytes(reference.points.cdata(), reference.points.size() * sizeof(PXR_NS::GfVec3f));
                placed.referenceDigest = hasher.finalize();
            } else if (reference.status == SceneReferencePoints::eStatusTopologyChanges) {
                appendPath(prim.GetPath(), &placement.topologyChanges);
            } else if (reference.status == SceneReferencePoints::eStatusCannotSkin) {
                appendPath(prim.GetPath(), &placement.cannotSkin);
            }
        }
        if (projection.held && clashesWithAnotherProjection(prim, placed, projection, materialPath)) {
            placement.clashes.push_back(prim.GetPath());
        }
        placement.prims.push_back(placed);
    }
    if (placement.animated) {
        for (double frame : SceneNodeAuthoring::getSampleFrames(range)) {
            PXR_NS::UsdGeomXformCache cache = cacheAt(frame);
            for (std::size_t i = 0; i < gprims.size(); ++i) {
                if (placement.prims[i].animated) {
                    placement.prims[i].matrices[frame] = cache.GetLocalToWorldTransform(gprims[i]);
                }
            }
        }
    }

    return placement;
} // readProjectionPlacement

const U64 kReplaceFilterKey = 0x5245504c4d544cULL;

bool
isMaterialPrim(const PXR_NS::UsdPrim& prim)
{
    return prim.IsA<PXR_NS::UsdShadeMaterial>();
}

// A binding to an old material, as plain data: the memo outlives the stage it was found on.
struct RetargetedBinding {
    PXR_NS::SdfPath prim;
    PXR_NS::TfToken name;
    // The relationship's composed targets upstream.
    PXR_NS::SdfPathVector targets;
    PXR_NS::SdfPath collection;
    PXR_NS::SdfPath material;
};

struct ReplaceWalk {
    std::vector<RetargetedBinding> retargets;
    // The native instances holding bindings to an old material, which are kept.
    std::vector<PXR_NS::SdfPath> instances;
    // The old materials something is bound to, kept bindings included.
    PXR_NS::SdfPathSet used;
    // The gprims and native instance roots whose resolved material is a retargeted binding's.
    std::vector<PXR_NS::SdfPath> gprims;
    std::vector<PXR_NS::SdfPath> instanceRoots;
    // The Volume prims among gprims: a prim's type is part of the structure the walk is
    // remembered by, so only these need the stage again for the grids they bind.
    std::vector<PXR_NS::SdfPath> volumes;
};

// A binding reaches only the prims at or below the one holding it, and of those only the ones
// it wins for in some purpose: a prim with a stronger binding of its own keeps its material.
void
findReplacedPrims(const PXR_NS::UsdStageRefPtr& stage,
                  ReplaceWalk* walk)
{
    PXR_NS::SdfPathSet relationships;
    std::vector<PXR_NS::SdfPath> holders;
    for (const RetargetedBinding& retarget : walk->retargets) {
        relationships.insert(retarget.prim.AppendProperty(retarget.name));
        holders.push_back(retarget.prim);
    }
    const PXR_NS::TfTokenVector purposes = PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialPurposes();
    PXR_NS::UsdShadeMaterialBindingAPI::BindingsCache bindingsCache;
    PXR_NS::UsdShadeMaterialBindingAPI::CollectionQueryCache collectionCache;
    for (const PXR_NS::SdfPath& path : getOutermostPaths(holders)) {
        PXR_NS::UsdPrimRange range(stage->GetPrimAtPath(path));
        for (PXR_NS::UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
            const bool instance = it->IsInstance();
            if (instance) {
                it.PruneChildren();
            } else if (!it->IsA<PXR_NS::UsdGeomGprim>()) {
                continue;
            }
            const PXR_NS::UsdShadeMaterialBindingAPI binding(*it);
            bool replaced = false;
            for (const PXR_NS::TfToken& purpose : purposes) {
                PXR_NS::UsdRelationship winner;
                binding.ComputeBoundMaterial(&bindingsCache, &collectionCache, purpose, &winner);
                if (winner && relationships.count(winner.GetPath())) {
                    replaced = true;
                    break;
                }
            }
            if (replaced) {
                (instance ? walk->instanceRoots : walk->gprims).push_back(it->GetPath());
                if (!instance && (it->GetTypeName() == PXR_NS::TfToken("Volume"))) {
                    walk->volumes.push_back(it->GetPath());
                }
            }
        }
    }
}

std::string
hexSuffix(const std::string& text)
{
    // FNV-1a, so the name is the same in every process and every session.
    std::uint64_t hash = 1469598103934665603ULL;

    for (const char c : text) {
        hash = (hash ^ (std::uint64_t)(unsigned char)c) * 1099511628211ULL;
    }
    char buffer[17];
    std::snprintf(buffer, sizeof(buffer), "%016llx", (unsigned long long)hash);

    return std::string(buffer);
}

bool
isBlank(const std::string& text)
{
    return text.find_first_not_of(" \t\r\n") == std::string::npos;
}

// Counts, when it goes out of scope, an evaluation that borrowed a stage of the Scene input,
// whichever step borrowed it.
struct StageBorrowCounter {
    const SceneQueryPool::Lease& lease;
    std::atomic<U64>& count;

    ~StageBorrowCounter()
    {
        if (lease.isValid()) {
            ++count;
        }
    }
};

PXR_NS::SdfPath
getRootPrim(const PXR_NS::SdfPath& path)
{
    PXR_NS::SdfPath root = path;

    while (!root.IsRootPrimPath() && !root.IsEmpty() && (root != PXR_NS::SdfPath::AbsoluteRootPath())) {
        root = root.GetParentPath();
    }

    return root;
}
} // anonymous namespace

struct USDAssignMaterial::PlacementMemo {
    std::mutex lock;
    bool valid = false;
    U64 key = 0;
    std::shared_ptr<const ProjectionPlacement> placement;
    // Finding them walks the whole stage, so only a new input scene pays for it, not each change to
    // this node's own controls or the frame range.
    bool prototypesValid = false;
    U64 prototypesKey = 0;
    std::shared_ptr<const PXR_NS::SdfPathSet> prototypes;
};

struct USDAssignMaterial::WalkMemo {
    std::mutex lock;
    bool valid = false;
    U64 key = 0;
    SceneLoadSetPtr loadSet;
    std::vector<RootMatches> roots;
    std::vector<InstanceBinding> instances;
    std::vector<PXR_NS::SdfPath> subsets;
    QStringList skipped;
    ReplaceWalk replace;
    U64 walkCount = 0;
};

USDAssignMaterial::USDAssignMaterial(NodePtr node)
    : NativeEffectBase(node)
    , _placementMemo(new PlacementMemo)
    , _walkMemo(new WalkMemo)
{
}

USDAssignMaterial::~USDAssignMaterial()
{
}

U64
USDAssignMaterial::getPatternQueryCount() const
{
    return _patternMatches.getQueryCount();
}

U64
USDAssignMaterial::getMatchWalkCount() const
{
    std::lock_guard<std::mutex> l(_walkMemo->lock);

    return _walkMemo->walkCount;
}

U64
USDAssignMaterial::getMaterialSearchCount() const
{
    return _graftMemo.getMaterialSearchCount();
}

U64
USDAssignMaterial::getStageBorrowCount() const
{
    return _stageBorrowCount;
}

const NodeSpec*
USDAssignMaterial::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDAssignMaterial::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Mode"));
    mode->setName(kUSDAssignMaterialParamMode);
    mode->setHintToolTip(tr("Whether the material is bound to the prims a pattern names, or replaces other materials "
                            "wherever they are bound."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("assign", tr("Assign").toStdString(),
                                       tr("Bind the material to the prims Prim Pattern names.").toStdString()));
        options.push_back(ChoiceOption("replace", tr("Replace").toStdString(),
                                       tr("Point every binding to the materials Replace Material names at the material "
                                          "instead, so whatever was bound to them takes it.")
                                           .toStdString()));
        mode->populateChoices(options);
    }
    mode->setDefaultValue((int)eModeAssign);
    mode->setAnimationEnabled(false);
    page->addKnob(mode);
    _mode = mode;

    KnobStringPtr primPattern = createKnob<KnobString>(tr("Prim Pattern"));
    primPattern->setName(kUSDAssignMaterialParamPrimPattern);
    primPattern->setHintToolTip(tr("The prims to bind the material to: a USD path expression, such as /Asset/geo/* or "
                                   "/World//*Light*, where // spans any depth and spaces join several paths. "
                                   "Their descendants take the material too, unless their own binding is stronger. "
                                   "A blank pattern binds nothing, and the node warns when there is a material it would have bound."));
    primPattern->setAnimationEnabled(false);
    primPattern->setPrimPathHint(KnobString::ePrimPathHintPattern);
    page->addKnob(primPattern);
    _primPattern = primPattern;

    KnobStringPtr replaceMaterial = createKnob<KnobString>(tr("Replace Material"));
    replaceMaterial->setName(kUSDAssignMaterialParamReplaceMaterial);
    replaceMaterial->setHintToolTip(tr("The materials to replace: a USD path expression, such as /materials/Old or "
                                       "/materials/Wood*, where spaces join several paths. Only Material prims count; "
                                       "every binding to one of them, direct or through a collection, is pointed at "
                                       "the material, keeping its strength."));
    replaceMaterial->setAnimationEnabled(false);
    replaceMaterial->setPrimPathHint(KnobString::ePrimPathHintPattern);
    replaceMaterial->setSecretByDefault(true);
    page->addKnob(replaceMaterial);
    _replaceMaterial = replaceMaterial;

    KnobStringPtr materialPath = createKnob<KnobString>(tr("Material Path"));
    materialPath->setName(kUSDAssignMaterialParamMaterialPath);
    materialPath->setHintToolTip(tr("The material already in the scene to bind, such as /materials/Metal. Unused while the "
                                    "Material input is connected: its first material is bound instead."));
    materialPath->setAnimationEnabled(false);
    materialPath->setPrimPathHint(KnobString::ePrimPathHintPath);
    page->addKnob(materialPath);
    _materialPath = materialPath;

    KnobChoicePtr purpose = createKnob<KnobChoice>(tr("Purpose"));
    purpose->setName(kUSDAssignMaterialParamPurpose);
    purpose->setHintToolTip(tr("Which renders the binding is for."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("all", tr("All").toStdString(),
                                       tr("Every render: the binding any purpose falls back to.").toStdString()));
        options.push_back(ChoiceOption("full", tr("Full").toStdString(),
                                       tr("Final-quality renders only.").toStdString()));
        options.push_back(ChoiceOption("preview", tr("Preview").toStdString(),
                                       tr("Interactive previews only, such as the Viewer.").toStdString()));
        purpose->populateChoices(options);
    }
    purpose->setDefaultValue((int)ePurposeAll);
    purpose->setAnimationEnabled(false);
    page->addKnob(purpose);
    _purpose = purpose;

    KnobChoicePtr strength = createKnob<KnobChoice>(tr("Strength"));
    strength->setName(kUSDAssignMaterialParamStrength);
    strength->setHintToolTip(tr("Whether the binding overrides the bindings the matched prims' descendants already have."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("strongerThanDescendants", tr("Stronger Than Descendants").toStdString(),
                                       tr("The material replaces every binding below the matched prims, so a later "
                                          "assign always wins.")
                                           .toStdString()));
        options.push_back(ChoiceOption("weakerThanDescendants", tr("Weaker Than Descendants").toStdString(),
                                       tr("Prims below the matches that have a binding of their own keep it; the material "
                                          "only fills in where there is none.")
                                           .toStdString()));
        strength->populateChoices(options);
    }
    strength->setDefaultValue((int)eStrengthStrongerThanDescendants);
    strength->setAnimationEnabled(false);
    page->addKnob(strength);
    _strength = strength;
} // USDAssignMaterial::initializeKnobs

void
USDAssignMaterial::onKnobsLoaded()
{
    NativeEffectBase::onKnobsLoaded();
    refreshMaterialPathEnabled();
    refreshModeKnobs();
}

bool
USDAssignMaterial::knobChanged(KnobI* k,
                               ValueChangedReasonEnum /*reason*/,
                               ViewSpec /*view*/,
                               double /*time*/,
                               bool /*originatedFromMainThread*/)
{
    KnobChoicePtr mode = _mode.lock();

    if (!k || !mode || (k != mode.get())) {
        return false;
    }
    refreshModeKnobs();

    return true;
}

void
USDAssignMaterial::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    refreshMaterialPathEnabled();
}

SceneEvaluationContext
USDAssignMaterial::getSceneInputContext(int inputNb,
                                        const SceneEvaluationContext& ctx,
                                        double time,
                                        ViewIdx view) const
{
    if (inputNb != kUSDAssignMaterialInputMaterial) {
        return ctx;
    }
    AppInstancePtr app = getApp();

    return SceneNodeAuthoring::getSharedMaterialContext(ctx, app ? app->getProject()->getProjectMaterialsScope(time, view) : std::string());
}

void
USDAssignMaterial::mapSceneInputReach(int inputNb,
                                      double time,
                                      ViewIdx view,
                                      const std::vector<std::string>& in,
                                      std::vector<std::string>* out) const
{
    if (inputNb != kUSDAssignMaterialInputMaterial) {
        *out = in;

        return;
    }
    AppInstancePtr app = getApp();

    SceneNodeAuthoring::mapSharedMaterialReach(&_graftMemo, app ? app->getProject()->getProjectMaterialsScope(time, view) : std::string(), in, out);
}

void
USDAssignMaterial::refreshModeKnobs()
{
    KnobChoicePtr mode = _mode.lock();

    if (!mode) {
        return;
    }
    const bool replacing = (mode->getValue() == (int)eModeReplace);
    for (const KnobIPtr& knob : std::vector<KnobIPtr> { _primPattern.lock(), _purpose.lock(), _strength.lock() }) {
        if (knob) {
            knob->setSecret(replacing);
        }
    }
    KnobStringPtr replaceMaterial = _replaceMaterial.lock();
    if (replaceMaterial) {
        replaceMaterial->setSecret(!replacing);
    }
}

void
USDAssignMaterial::refreshMaterialPathEnabled()
{
    KnobStringPtr materialPath = _materialPath.lock();

    if (materialPath) {
        materialPath->setAllDimensionsEnabled(!getInput(kUSDAssignMaterialInputMaterial));
    }
}

StatusEnum
USDAssignMaterial::renderScene(const SceneRenderActionArgs& args,
                               ScenePayload* outputScene,
                               std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(kUSDAssignMaterialInputScene);
    KnobStringPtr patternKnob = _primPattern.lock();
    KnobStringPtr materialPathKnob = _materialPath.lock();
    KnobChoicePtr purposeKnob = _purpose.lock();
    KnobChoicePtr strengthKnob = _strength.lock();
    KnobChoicePtr modeKnob = _mode.lock();
    KnobStringPtr replaceKnob = _replaceMaterial.lock();
    AppInstancePtr app = getApp();
    if (!patternKnob || !materialPathKnob || !purposeKnob || !strengthKnob || !modeKnob || !replaceKnob || !app || !app->getProject()) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }
    const bool replacing = (modeKnob->getValue() == (int)eModeReplace);
    const std::string pattern = replacing ? std::string() : patternKnob->getValue();
    const std::string replacePattern = replacing ? replaceKnob->getValue() : std::string();
    const std::string scope = app->getProject()->getProjectMaterialsScope();
    const bool materialConnected = args.inputScenes.count(kUSDAssignMaterialInputMaterial) > 0;
    QStringList warnings;
    const auto nameSome = [](const std::vector<PXR_NS::SdfPath>& paths) {
        const int count = (int)paths.size();
        QStringList named;
        for (int i = 0; i < std::min(count, kMaxPathsNamed); ++i) {
            named += QString::fromStdString(paths[i].GetString());
        }
        QString list = named.join(QLatin1String(", "));
        if (count > kMaxPathsNamed) {
            list = tr("%1 and %2 more").arg(list).arg(count - kMaxPathsNamed);
        }

        return list;
    };

    const auto nodeName = [this]() { return getScriptName_mt_safe(); };
    ScenePayload base = upstream;
    ScenePayload graftedMaterial;
    std::string materialPath;
    SceneGeometryProjection projection;
    std::shared_ptr<const ProjectionPlacement> placement = std::make_shared<ProjectionPlacement>();
    if (materialConnected) {
        SceneMaterialGraft graft;
        bool grafted = false;
        {
            const utilityProfile::Span timed("assign_material_graft", nodeName);
            grafted = SceneNodeAuthoring::graftSharedMaterial(args.getInputScene(kUSDAssignMaterialInputMaterial), args.getInputContext(kUSDAssignMaterialInputMaterial), scope, getScriptName_mt_safe(), getNode(), &_graftMemo, &graft, errorMessage);
        }
        if (!grafted) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (graft.materialPath.empty()) {
            *errorMessage = tr("The Material input holds no material.").toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        for (const SceneLayerEntry& entry : SceneOps::getLayers(graft.payload)) {
            base = SceneOps::appendEntry(base, entry);
        }
        materialPath = graft.materialPath;
        graftedMaterial = graft.payload;
        projection = graft.projection;
        if (!graft.unmappedLinks.empty()) {
            QString warning = tr("These relationship targets and connections of the material lie under no root prim of the "
                                 "Material input, so the grafted properties are authored without them:");
            for (const SceneUnmappedLink& link : graft.unmappedLinks) {
                warning += QLatin1Char('\n') + tr("%1 -> %2").arg(QString::fromStdString(link.propertyPath)).arg(QString::fromStdString(link.targetPath));
            }
            warnings += warning;
        }
    } else {
        materialPath = materialPathKnob->getValue();
        if (!isBlank(materialPath)) {
            PXR_NS::SdfPath path;
            if (!SceneNodeAuthoring::getPrimPath(materialPathKnob, &path, errorMessage)) {
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            materialPath = path.GetString();
        }
    }

    PXR_NS::TfToken bindingPurpose;
    switch (purposeKnob->getValue()) {
    case ePurposeFull:
        bindingPurpose = PXR_NS::UsdShadeTokens->full;
        break;
    case ePurposePreview:
        bindingPurpose = PXR_NS::UsdShadeTokens->preview;
        break;
    default:
        bindingPurpose = PXR_NS::UsdShadeTokens->allPurpose;
        break;
    }
    const PXR_NS::TfToken bindingStrength = (strengthKnob->getValue() == (int)eStrengthWeakerThanDescendants) ? PXR_NS::UsdShadeTokens->weakerThanDescendants : PXR_NS::UsdShadeTokens->strongerThanDescendants;

    std::vector<RootMatches> roots;
    std::vector<InstanceBinding> instances;
    std::vector<SubsetBinding> subsets;
    std::vector<RetargetedBinding> retargets;
    std::vector<PXR_NS::SdfPath> replacedGprims;
    std::vector<InstanceBinding> replacedInstances;
    // The prims whose volumes the material's grids are checked against.
    std::vector<PXR_NS::SdfPath> boundPaths;
    SceneQueryPool::Lease lease;
    const StageBorrowCounter borrowCounter { lease, _stageBorrowCount };
    PXR_NS::UsdStageRefPtr stage;
    // Borrowed lazily: with a remembered walk, an edit that leaves the scene's structure alone
    // need not compose the scene at all.
    const auto acquireStage = [&]() {
        if (stage || upstream.isEmpty()) {
            return true;
        }
        if (!lease.isValid()) {
            const utilityProfile::Span timed("assign_material_borrow", nodeName);
            lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
        }
        stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return false;
        }

        return true;
    };
    const auto checkSceneMaterial = [&](const QString& consequence) {
        const PXR_NS::UsdPrim materialPrim = stage->GetPrimAtPath(PXR_NS::SdfPath(materialPath));
        if (!materialPrim || !materialPrim.IsA<PXR_NS::UsdShadeMaterial>()) {
            warnings += tr("%1 is not a material in the input scene; %2").arg(QString::fromStdString(materialPath)).arg(consequence)
                + QString::fromStdString(SceneNodeAuthoring::describeGraftedMaterials(SceneNodeAuthoring::findGraftedMaterials(stage, materialPath, scope), scope));
        }
        SceneNodeAuthoring::readGeometryProjection(materialPrim, &projection);
    };
    if (replacing && !isBlank(replacePattern)) {
        U64 structureDigest = 0;
        if (!upstream.isEmpty()) {
            const utilityProfile::Span timed("assign_material_structure", nodeName);
            structureDigest = SceneOps::getStructureDigest(upstream);
        }
        SceneNodeAuthoring::PatternMatches matched;
        bool matchedOk = false;
        {
            const utilityProfile::Span timed("assign_material_match", nodeName);
            matchedOk = SceneNodeAuthoring::matchPattern(&_replaceMatches, upstream, replacePattern, args.context, kReplaceFilterKey, isMaterialPrim, &lease, &matched, errorMessage, false, structureDigest);
        }
        if (!matchedOk) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (matched.paths.empty()) {
            warnings += QString::fromStdString(SceneNodeAuthoring::describeNoMaterialMatch(this, upstream, args.context, &lease, replacePattern, matched,
                                                                                           tr("no material is replaced, and the scene is passed through unchanged")
                                                                                               .toStdString()));
        } else if (isBlank(materialPath)) {
            warnings += tr("There is no material to bind: connect the Material input or set Material Path. The scene is "
                           "passed through unchanged.");
        } else {
            const PXR_NS::SdfPath newMaterial(materialPath);
            U64 walkKey = 0;
            if (structureDigest) {
                ContentHasher keyHasher;
                keyHasher.appendString(kUSDAssignMaterialParamReplaceMaterial);
                keyHasher.appendU64(structureDigest);
                keyHasher.appendString(materialPath);
                keyHasher.appendU64(matched.paths.size());
                for (const PXR_NS::SdfPath& path : matched.paths) {
                    keyHasher.appendString(path.GetString());
                }
                walkKey = keyHasher.finalize();
            }
            ReplaceWalk walk;
            bool walked = false;
            if (walkKey) {
                std::lock_guard<std::mutex> l(_walkMemo->lock);
                const SceneEvaluationContext remembered(0, _walkMemo->loadSet);
                if (_walkMemo->valid && (_walkMemo->key == walkKey) && remembered.hasSameLoadSet(args.context)) {
                    walk = _walkMemo->replace;
                    walked = true;
                }
            }
            if (!walked) {
                if (!acquireStage()) {
                    return eStatusFailed;
                }
                const utilityProfile::Span timed("assign_material_binding_walk", nodeName);
                SceneNodeAuthoring::SceneMaterialBindings found;
                SceneNodeAuthoring::findMaterialBindings(stage, PXR_NS::SdfPathSet(matched.paths.begin(), matched.paths.end()), newMaterial, &found);
                walk = ReplaceWalk();
                for (const SceneNodeAuthoring::SceneMaterialBindingRef& ref : found.bindings) {
                    RetargetedBinding retarget;
                    retarget.prim = ref.relationship.GetPrim().GetPath();
                    retarget.name = ref.relationship.GetName();
                    ref.relationship.GetTargets(&retarget.targets);
                    retarget.collection = ref.collectionPath;
                    retarget.material = ref.materialPath;
                    walk.retargets.push_back(retarget);
                    walk.used.insert(ref.materialPath);
                }
                for (const SceneNodeAuthoring::SceneMaterialBindingRef& ref : found.instanceBindings) {
                    if (std::find(walk.instances.begin(), walk.instances.end(), ref.instancePath) == walk.instances.end()) {
                        walk.instances.push_back(ref.instancePath);
                    }
                    walk.used.insert(ref.materialPath);
                }
                findReplacedPrims(stage, &walk);
                std::lock_guard<std::mutex> l(_walkMemo->lock);
                ++_walkMemo->walkCount;
                _walkMemo->valid = (walkKey != 0);
                _walkMemo->key = walkKey;
                _walkMemo->loadSet = args.context.loadSet;
                _walkMemo->replace = walk;
            }
            retargets = walk.retargets;
            replacedGprims = walk.gprims;
            for (const PXR_NS::SdfPath& root : walk.instanceRoots) {
                InstanceBinding instance;
                instance.root = root;
                replacedInstances.push_back(instance);
            }
            std::vector<PXR_NS::SdfPath> unused;
            for (const PXR_NS::SdfPath& path : matched.paths) {
                if ((path != newMaterial) && !walk.used.count(path)) {
                    unused.push_back(path);
                }
            }
            if ((matched.paths.size() == 1) && (matched.paths[0] == newMaterial)) {
                warnings += tr("Replace Material matches only %1, the material being bound, so nothing is replaced.")
                                .arg(QString::fromStdString(materialPath));
            } else if (!unused.empty()) {
                warnings += tr("Nothing in the scene is bound to these materials, so there is nothing of theirs to replace: %1")
                                .arg(nameSome(unused));
            }
            if (!walk.instances.empty()) {
                warnings += tr("These native instances hold bindings to a replaced material, which cannot be edited from "
                               "outside the instance, so they keep it: %1")
                                .arg(nameSome(walk.instances));
            }
            if (!retargets.empty()) {
                // With the material from the Material input and no volume among the replaced
                // prims, only a projection's placement still reads the scene, and borrows it then.
                boundPaths = walk.volumes;
                if ((!materialConnected || !boundPaths.empty()) && !acquireStage()) {
                    return eStatusFailed;
                }
                if (!materialConnected && stage) {
                    checkSceneMaterial(tr("the bindings are pointed at it anyway."));
                }
            }
        }
    } else if (!isBlank(pattern)) {
        // With the material from the Material input, nothing below reads an attribute value of the
        // scene unless a projection is placed, so an edit leaving the scene's structure alone, a
        // transform's, keeps the matches and their walk.
        U64 structureDigest = 0;
        if (materialConnected && !upstream.isEmpty()) {
            const utilityProfile::Span timed("assign_material_structure", nodeName);
            structureDigest = SceneOps::getStructureDigest(upstream);
        }
        SceneNodeAuthoring::PatternMatches matched;
        bool matchedOk = false;
        {
            const utilityProfile::Span timed("assign_material_match", nodeName);
            matchedOk = SceneNodeAuthoring::matchPattern(&_patternMatches, upstream, pattern, args.context, 0, SceneNodeAuthoring::PatternFilter(), &lease, &matched, errorMessage, true, structureDigest);
        }
        if (!matchedOk) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        const std::vector<PXR_NS::SdfPath>& found = matched.paths;
        U64 walkKey = 0;
        if (structureDigest) {
            ContentHasher keyHasher;
            keyHasher.appendU64(structureDigest);
            keyHasher.appendString(scope);
            keyHasher.appendString(bindingPurpose.GetString());
            keyHasher.appendU64(found.size());
            for (const PXR_NS::SdfPath& path : found) {
                keyHasher.appendString(path.GetString());
            }
            walkKey = keyHasher.finalize();
        }
        QStringList skipped;
        std::vector<PXR_NS::SdfPath> subsetPaths;
        bool walked = false;
        if (walkKey) {
            std::lock_guard<std::mutex> l(_walkMemo->lock);
            const SceneEvaluationContext remembered(0, _walkMemo->loadSet);
            if (_walkMemo->valid && (_walkMemo->key == walkKey) && remembered.hasSameLoadSet(args.context)) {
                roots = _walkMemo->roots;
                instances = _walkMemo->instances;
                subsetPaths = _walkMemo->subsets;
                skipped = _walkMemo->skipped;
                walked = true;
            }
        }
        if (!walked) {
            if (!acquireStage()) {
                return eStatusFailed;
            }
            std::unordered_map<PXR_NS::SdfPath, std::size_t, PXR_NS::SdfPath::Hash> rootIndices;
            std::unordered_map<PXR_NS::SdfPath, std::size_t, PXR_NS::SdfPath::Hash> instanceIndices;
            const auto noteInstance = [&](const PXR_NS::SdfPath& instanceRoot, const PXR_NS::SdfPath& narrowMatch) {
                const std::pair<std::unordered_map<PXR_NS::SdfPath, std::size_t, PXR_NS::SdfPath::Hash>::iterator, bool> added = instanceIndices.emplace(instanceRoot, instances.size());
                if (added.second) {
                    InstanceBinding instance;
                    instance.root = instanceRoot;
                    const PXR_NS::UsdRelationship direct = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(instanceRoot)).GetDirectBindingRel(bindingPurpose);
                    instance.alreadyBound = direct && direct.HasAuthoredTargets();
                    instances.push_back(instance);
                }
                InstanceBinding& instance = instances[added.first->second];
                if (narrowMatch.IsEmpty()) {
                    instance.wholeInstanceMatched = true;
                } else {
                    instance.narrowMatches.push_back(narrowMatch);
                }
            };
            const utilityProfile::Span walk("assign_material_prim_walk", nodeName);
            std::vector<PXR_NS::SdfPath> unproxied;
            for (const PXR_NS::SdfPath& path : found) {
                const PXR_NS::SdfPath root = getRootPrim(path);
                if (!scope.empty() && (root.GetName() == scope)) {
                    skipped += QString::fromStdString(path.GetString());
                    continue;
                }
                const PXR_NS::UsdPrim matched = stage->GetPrimAtPath(path);
                if (matched.IsInstanceProxy()) {
                    noteInstance(getInstanceRoot(matched), path);
                    continue;
                }
                if (matched.IsA<PXR_NS::UsdGeomSubset>()) {
                    subsetPaths.push_back(path);
                }
                unproxied.push_back(path);
            }
            for (const PXR_NS::SdfPath& path : getOutermostPaths(unproxied)) {
                PXR_NS::UsdPrimRange range(stage->GetPrimAtPath(path));
                for (PXR_NS::UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
                    if (it->IsInstance()) {
                        noteInstance(it->GetPath(), PXR_NS::SdfPath());
                        it.PruneChildren();
                    }
                }
            }
            for (const PXR_NS::SdfPath& path : unproxied) {
                const PXR_NS::SdfPath root = getRootPrim(path);
                if (stage->GetPrimAtPath(path).IsInstance() && instances[instanceIndices[path]].alreadyBound) {
                    continue;
                }
                const std::pair<std::unordered_map<PXR_NS::SdfPath, std::size_t, PXR_NS::SdfPath::Hash>::iterator, bool> inserted = rootIndices.emplace(root, roots.size());
                if (inserted.second) {
                    RootMatches matches;
                    matches.root = root;
                    matches.existingBindings = SceneNodeAuthoring::getCollectionBindingNames(stage->GetPrimAtPath(root));
                    roots.push_back(matches);
                }
                roots[inserted.first->second].paths.push_back(path);
            }
            PXR_NS::SdfPathSet collected;
            for (const RootMatches& matches : roots) {
                collected.insert(matches.paths.begin(), matches.paths.end());
            }
            for (InstanceBinding& instance : instances) {
                if (instance.alreadyBound) {
                    // A stronger collection binding from an ancestor would win over the kept direct binding.
                    const std::unordered_map<PXR_NS::SdfPath, std::size_t, PXR_NS::SdfPath::Hash>::const_iterator root = rootIndices.find(getRootPrim(instance.root));
                    if ((root != rootIndices.end()) && isUnderAny(instance.root, collected)) {
                        roots[root->second].excludes.push_back(instance.root);
                    }
                    continue;
                }
                if (instance.wholeInstanceMatched) {
                    continue;
                }
                const PXR_NS::SdfPathSet narrowMatches(instance.narrowMatches.begin(), instance.narrowMatches.end());
                bool everyGprimMatched = true;
                PXR_NS::UsdPrimRange range(stage->GetPrimAtPath(instance.root), PXR_NS::UsdTraverseInstanceProxies());
                for (PXR_NS::UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
                    // A match covers all below it, so any gprim the walk still reaches is left out.
                    if (narrowMatches.count(it->GetPath())) {
                        it.PruneChildren();
                    } else if (it->IsA<PXR_NS::UsdGeomGprim>()) {
                        everyGprimMatched = false;
                        break;
                    }
                }
                // Binding the whole instance then reaches nothing the pattern left out.
                instance.wholeInstanceMatched = everyGprimMatched;
            }
            std::lock_guard<std::mutex> l(_walkMemo->lock);
            ++_walkMemo->walkCount;
            _walkMemo->valid = (walkKey != 0);
            _walkMemo->key = walkKey;
            _walkMemo->loadSet = args.context.loadSet;
            _walkMemo->roots = roots;
            _walkMemo->instances = instances;
            _walkMemo->subsets = subsetPaths;
            _walkMemo->skipped = skipped;
        }
        // A remembered walk leaves the stage unborrowed, and the checks below read the matches' volumes and the material on it.
        if ((!roots.empty() || !instances.empty()) && !isBlank(materialPath) && !acquireStage()) {
            return eStatusFailed;
        }
        // Families are attribute values, which the remembered walk does not follow, so they are read each time.
        if (!isBlank(materialPath) && stage) {
            const PXR_NS::TfToken materialBind("materialBind");
            const PXR_NS::TfToken familyTypeName("subsetFamily:materialBind:familyType");
            std::vector<PXR_NS::SdfPath> moved;
            std::vector<PXR_NS::SdfPath> notFaces;
            QStringList movedFrom;
            for (const PXR_NS::SdfPath& path : subsetPaths) {
                const PXR_NS::UsdGeomSubset subset(stage->GetPrimAtPath(path));
                PXR_NS::TfToken elementType;
                subset.GetElementTypeAttr().Get(&elementType);
                if (elementType != PXR_NS::UsdGeomTokens->face) {
                    notFaces.push_back(path);
                    continue;
                }
                SubsetBinding bound;
                bound.path = path;
                PXR_NS::TfToken family;
                subset.GetFamilyNameAttr().Get(&family);
                if (!family.IsEmpty() && (family != materialBind)) {
                    moved.push_back(path);
                    movedFrom += QString::fromStdString(family.GetString());
                }
                const PXR_NS::UsdAttribute familyType = stage->GetPrimAtPath(path.GetParentPath()).GetAttribute(familyTypeName);
                if (!(familyType && familyType.HasAuthoredValue())) {
                    bound.familyType = PXR_NS::UsdGeomTokens->nonOverlapping;
                }
                subsets.push_back(bound);
            }
            // USD rejects an unrestricted materialBind family, so a mesh whose subsets share faces gets no family type from the node.
            std::map<PXR_NS::SdfPath, std::vector<std::size_t>> byMesh;
            for (std::size_t i = 0; i < subsets.size(); ++i) {
                byMesh[subsets[i].path.GetParentPath()].push_back(i);
            }
            std::vector<PXR_NS::SdfPath> overlapping;
            for (const std::pair<const PXR_NS::SdfPath, std::vector<std::size_t>>& mesh : byMesh) {
                std::vector<PXR_NS::SdfPath> members;
                for (std::size_t i : mesh.second) {
                    members.push_back(subsets[i].path);
                }
                PXR_NS::UsdShadeMaterialBindingAPI meshBinding(stage->GetPrimAtPath(mesh.first));
                for (const PXR_NS::UsdGeomSubset& existing : meshBinding.GetMaterialBindSubsets()) {
                    if (std::find(members.begin(), members.end(), existing.GetPath()) == members.end()) {
                        members.push_back(existing.GetPath());
                    }
                }
                std::unordered_map<int, PXR_NS::SdfPath> owner;
                std::vector<PXR_NS::SdfPath> clashes;
                for (const PXR_NS::SdfPath& member : members) {
                    PXR_NS::VtIntArray indices;
                    PXR_NS::UsdGeomSubset(stage->GetPrimAtPath(member)).GetIndicesAttr().Get(&indices, PXR_NS::UsdTimeCode::EarliestTime());
                    for (int index : indices) {
                        const std::pair<std::unordered_map<int, PXR_NS::SdfPath>::iterator, bool> inserted = owner.emplace(index, member);
                        if (!inserted.second && (inserted.first->second != member)) {
                            for (const PXR_NS::SdfPath& clash : { inserted.first->second, member }) {
                                if (std::find(clashes.begin(), clashes.end(), clash) == clashes.end()) {
                                    clashes.push_back(clash);
                                }
                            }
                        }
                    }
                }
                if (!clashes.empty()) {
                    overlapping.insert(overlapping.end(), clashes.begin(), clashes.end());
                    for (std::size_t i : mesh.second) {
                        subsets[i].familyType = PXR_NS::TfToken();
                    }
                }
            }
            if (!overlapping.empty()) {
                warnings += tr("These materialBind subsets share faces. Materials bind through a family that requires non-overlapping "
                               "subsets, so the faces they share resolve to one material, chosen by USD: %1")
                                .arg(nameSome(overlapping));
            }
            if (!notFaces.empty()) {
                warnings += tr("These subsets are not face subsets and cannot take a material, so they stay in their family: %1")
                                .arg(nameSome(notFaces));
            }
            if (!moved.empty()) {
                movedFrom.removeDuplicates();
                warnings += tr("These subsets leave the family %1 for materialBind, the family materials are bound "
                               "through, so the family %1 no longer holds them: %2")
                                .arg(movedFrom.join(QLatin1String(", ")))
                                .arg(nameSome(moved));
            }
        }
        if (!skipped.isEmpty()) {
            warnings += tr("These matches lie inside the Materials Scope /%1 and are skipped: %2")
                            .arg(QString::fromStdString(scope))
                            .arg(skipped.join(QLatin1String(", ")));
        }
        if ((!roots.empty() || !instances.empty()) && !matched.warnings.empty()) {
            warnings += QString::fromStdString(SceneNodeAuthoring::describeReferenceWarnings(matched));
        }
        if (roots.empty() && instances.empty()) {
            warnings += QString::fromStdString(SceneNodeAuthoring::describeNoMatch(pattern, matched,
                                                                                   tr("the scene is passed through unchanged")
                                                                                       .toStdString()));
        } else if (isBlank(materialPath)) {
            warnings += tr("There is no material to bind: connect the Material input or set Material Path. The scene is "
                           "passed through unchanged.");
            roots.clear();
            instances.clear();
            subsets.clear();
        } else if (!materialConnected && stage) {
            checkSceneMaterial(tr("the binding is authored anyway."));
        }
        if (!roots.empty() && !isBlank(materialPath) && stage) {
            for (const RootMatches& matches : roots) {
                boundPaths.insert(boundPaths.end(), matches.paths.begin(), matches.paths.end());
            }
        }
    } else if (!replacing && !isBlank(materialPath)) {
        warnings += tr("Prim Pattern is empty: the material is bound to nothing.");
    }
    {
        std::vector<VolumeMissingGrids> boundVolumes;
        if (!boundPaths.empty() && stage) {
            boundVolumes = findVolumes(stage, boundPaths);
        }
        if (!boundVolumes.empty()) {
            // The material node sees no scene, so the grids it names are checked here, against the volumes it is bound to.
            PXR_NS::UsdStageRefPtr materialStage = materialConnected ? PXR_NS::UsdStageRefPtr() : stage;
            SceneQueryPool::Lease materialLease;
            if (materialConnected && !graftedMaterial.isEmpty()) {
                std::string leaseError;
                materialLease = SceneQueryPool::instance().borrow(graftedMaterial, args.context.loadSet, &leaseError);
                materialStage = materialLease.getStage();
                if (!materialStage && !leaseError.empty()) {
                    warnings += tr("The grids the material %1 reads could not be checked against its volumes: %2")
                                    .arg(QString::fromStdString(materialPath))
                                    .arg(QString::fromStdString(leaseError));
                }
            }
            std::vector<std::string> gridNames;
            if (materialStage) {
                gridNames = getMaterialGridNames(materialStage, PXR_NS::SdfPath(materialPath));
            }
            if (!gridNames.empty()) {
                const std::vector<VolumeMissingGrids> lacking = findVolumesMissingGrids(boundVolumes, gridNames);
                for (std::size_t i = 0; (i < lacking.size()) && ((int)i < kMaxPathsNamed); ++i) {
                    warnings += tr("The material %1 reads the grid %2, which the volume %3 does not bind as a field (it binds: %4).")
                                    .arg(QString::fromStdString(materialPath))
                                    .arg(QString::fromStdString(joinNames(lacking[i].missing)))
                                    .arg(QString::fromStdString(lacking[i].volume.GetString()))
                                    .arg(lacking[i].bound.empty() ? tr("no fields") : QString::fromStdString(joinNames(lacking[i].bound)));
                }
                if ((int)lacking.size() > kMaxPathsNamed) {
                    warnings += tr("%1 more volumes lack a grid the material reads.").arg((int)lacking.size() - kMaxPathsNamed);
                }
            }
        }
        const std::vector<InstanceBinding>& placedInstances = replacing ? replacedInstances : instances;
        if ((!roots.empty() || !placedInstances.empty() || !replacedGprims.empty()) && !projection.framePrimvar.empty()) {
            SceneLayerEdit range;
            app->getProject()->getFrameRange(&range.firstFrame, &range.lastFrame);
            const double framesPerSecond = app->getProject()->getProjectFrameRate();
            ContentHasher upstreamHasher;
            upstreamHasher.appendU64(upstream.getContentHash());
            SceneNodeAuthoring::appendUpstreamMetadata(upstream, &upstreamHasher);
            const U64 upstreamKey = upstreamHasher.finalize();
            ContentHasher keyHasher;
            keyHasher.appendU64(upstreamKey);
            keyHasher.appendString(materialPath);
            keyHasher.appendString(projection.framePrimvar);
            keyHasher.appendString(projection.referencePrimvar);
            keyHasher.appendBool(projection.held);
            keyHasher.appendDouble(projection.holdFrame);
            keyHasher.appendDouble(range.firstFrame);
            keyHasher.appendDouble(range.lastFrame);
            keyHasher.appendDouble(framesPerSecond);
            keyHasher.appendU64(placedInstances.size());
            for (const InstanceBinding& instance : placedInstances) {
                keyHasher.appendString(instance.root.GetString());
                keyHasher.appendBool(instance.alreadyBound);
            }
            keyHasher.appendU64(replacedGprims.size());
            for (const PXR_NS::SdfPath& path : replacedGprims) {
                keyHasher.appendString(path.GetString());
            }
            for (const RootMatches& matches : roots) {
                keyHasher.appendU64(matches.paths.size());
                for (const PXR_NS::SdfPath& path : matches.paths) {
                    keyHasher.appendString(path.GetString());
                }
                keyHasher.appendU64(matches.excludes.size());
                for (const PXR_NS::SdfPath& path : matches.excludes) {
                    keyHasher.appendString(path.GetString());
                }
            }
            const U64 placementKey = keyHasher.finalize();
            bool memoized = false;
            {
                std::lock_guard<std::mutex> l(_placementMemo->lock);
                if (_placementMemo->valid && (_placementMemo->key == placementKey)) {
                    placement = _placementMemo->placement;
                    memoized = true;
                }
            }
            if (!memoized) {
                if (!acquireStage()) {
                    return eStatusFailed;
                }
                const utilityProfile::Span timed("assign_material_placement", nodeName);
                std::shared_ptr<const PXR_NS::SdfPathSet> prototypes;
                {
                    std::lock_guard<std::mutex> l(_placementMemo->lock);
                    if (_placementMemo->prototypesValid && (_placementMemo->prototypesKey == upstreamKey)) {
                        prototypes = _placementMemo->prototypes;
                    }
                }
                if (!prototypes) {
                    prototypes = std::make_shared<const PXR_NS::SdfPathSet>(getPointInstancerPrototypes(stage));
                    std::lock_guard<std::mutex> l(_placementMemo->lock);
                    _placementMemo->prototypesValid = true;
                    _placementMemo->prototypesKey = upstreamKey;
                    _placementMemo->prototypes = prototypes;
                }
                placement = std::make_shared<const ProjectionPlacement>(readProjectionPlacement(stage, roots, placedInstances, replacedGprims, *prototypes, projection, materialPath, upstream, range, framesPerSecond));
                std::lock_guard<std::mutex> l(_placementMemo->lock);
                _placementMemo->valid = true;
                _placementMemo->key = placementKey;
                _placementMemo->placement = placement;
            }
            if (!placement->instanceRigid.empty()) {
                warnings += tr("These native instances hold prims that deform: the projection is placed once per "
                               "instance, so they take it rigidly and slide through the image. %1")
                                .arg(nameSome(placement->instanceRigid));
            }
            if (!placement->instanceOffsets.empty()) {
                warnings += tr("These native instances hold prims at an offset from the instance's root, from where the "
                               "projection is placed: it falls on them shifted by that offset. %1")
                                .arg(nameSome(placement->instanceOffsets));
            }
            if (!placement->pointInstanced.empty()) {
                warnings += tr("These matches are prototypes of a point instancer, whose instances share one placement: "
                               "each shows the image as it falls on the prototype. %1")
                                .arg(QString::fromStdString(placement->pointInstanced));
            }
            if (!placement->topologyChanges.empty()) {
                warnings += tr("The topology of these matches changes over the project's frame range, so their points at "
                               "the Frame Hold cannot apply: they take the projection rigidly and slide through the image. %1")
                                .arg(QString::fromStdString(placement->topologyChanges));
            }
            if (!placement->cannotSkin.empty()) {
                warnings += tr("USD cannot skin these matches, which are bound to a skeleton: they take the projection "
                               "rigidly and slide through the image. %1")
                                .arg(QString::fromStdString(placement->cannotSkin));
            }
            if (!placement->clashes.empty()) {
                warnings += tr("Another projection at Frame Hold %1 has placed these prims differently, %2 in all: %3. "
                               "Projections at one Frame Hold share a prim's placement, so they cannot both be correct: "
                               "this node's placement wins.")
                                .arg(projection.holdFrame)
                                .arg((int)placement->clashes.size())
                                .arg(nameSome(placement->clashes));
            }
        }
    }

    std::vector<PXR_NS::SdfPath> narrow;
    std::vector<PXR_NS::SdfPath> alreadyBound;
    std::vector<PXR_NS::SdfPath> instanceRoots;
    for (const InstanceBinding& instance : instances) {
        if (instance.alreadyBound) {
            alreadyBound.push_back(instance.root);
            continue;
        }
        instanceRoots.push_back(instance.root);
        if (!instance.wholeInstanceMatched) {
            narrow.push_back(instance.root);
        }
    }
    if (!narrow.empty()) {
        warnings += tr("Only some prims of these native instances match, but an instance takes a material only as a "
                       "whole, including the instances nested in it, so every prim of it takes the material: %1")
                        .arg(nameSome(narrow));
    }
    if (!alreadyBound.empty()) {
        warnings += tr("These native instances already have a direct material binding from upstream, which is kept: %1")
                        .arg(nameSome(alreadyBound));
    }

    if (roots.empty() && instanceRoots.empty() && retargets.empty()) {
        *outputScene = upstream;
        if (warnings.isEmpty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
        }

        return eStatusOK;
    }

    SceneNodeAuthoring::SceneCollectionBinding binding;
    binding.materialPath = materialPath;
    binding.bindingName = getBindingName(getFullyQualifiedName());
    binding.purpose = bindingPurpose;
    binding.strength = bindingStrength;

    SceneLayerMemo::AuthorFunc author = [this, roots, instanceRoots, subsets, retargets, binding, projection, placement](const SceneLayerEdit& edit,
                                                                                                                         std::string* error) {
        PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!stage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        // The layer stage holds none of upstream, so each relationship starts from its upstream
        // targets for the retarget to keep a collection binding's collection where it was.
        std::vector<SceneNodeAuthoring::SceneMaterialBindingRef> refs;
        for (const RetargetedBinding& retarget : retargets) {
            SceneNodeAuthoring::SceneMaterialBindingRef ref;
            ref.relationship = stage->OverridePrim(retarget.prim).CreateRelationship(retarget.name, false);
            if (!ref.relationship || !ref.relationship.SetTargets(retarget.targets)) {
                *error = tr("USD could not author the material binding %1.").arg(QString::fromStdString(retarget.prim.AppendProperty(retarget.name).GetString())).toStdString();

                return false;
            }
            ref.materialPath = retarget.material;
            ref.collectionPath = retarget.collection;
            refs.push_back(ref);
        }
        if (!refs.empty() && !SceneNodeAuthoring::retargetMaterialBindings(refs, PXR_NS::SdfPath(binding.materialPath), error)) {
            return false;
        }
        for (const RootMatches& matches : roots) {
            SceneNodeAuthoring::SceneCollectionBinding rootBinding = binding;
            rootBinding.includes = matches.paths;
            rootBinding.excludes = matches.excludes;
            rootBinding.existingBindings = matches.existingBindings;
            if (!SceneNodeAuthoring::authorCollectionBinding(stage->OverridePrim(matches.root), rootBinding, error)) {
                return false;
            }
        }
        for (const PXR_NS::SdfPath& instanceRoot : instanceRoots) {
            if (!SceneNodeAuthoring::authorMaterialBinding(stage->OverridePrim(instanceRoot), binding.materialPath, error, binding.purpose, binding.strength)) {
                return false;
            }
        }
        for (const SubsetBinding& bound : subsets) {
            const PXR_NS::UsdGeomSubset subset(stage->OverridePrim(bound.path));
            const PXR_NS::UsdAttribute family = subset.CreateFamilyNameAttr();
            if (!family || !family.Set(PXR_NS::TfToken("materialBind"))) {
                *error = tr("USD could not put the subset %1 in the materialBind family.").arg(QString::fromStdString(bound.path.GetString())).toStdString();

                return false;
            }
            if (!bound.familyType.IsEmpty()) {
                PXR_NS::UsdShadeMaterialBindingAPI mesh(stage->OverridePrim(bound.path.GetParentPath()));
                if (!mesh.SetMaterialBindSubsetsFamilyType(bound.familyType)) {
                    *error = tr("USD could not author the materialBind family type of %1.").arg(QString::fromStdString(bound.path.GetParentPath().GetString())).toStdString();

                    return false;
                }
            }
        }
        for (const PlacedPrim& placed : placement->prims) {
            const auto frameAt = [&placed](double frame) {
                const std::map<double, PXR_NS::GfMatrix4d>::const_iterator found = placed.matrices.find(frame);

                return (found != placed.matrices.end()) ? found->second : placed.matrices.begin()->second;
            };
            if (!SceneNodeAuthoring::authorProjectionFrame(stage->OverridePrim(placed.path), edit, projection, placed.animated, frameAt)) {
                *error = tr("USD could not author the projection's placement on %1.").arg(QString::fromStdString(placed.path.GetString())).toStdString();

                return false;
            }
            if (!placed.referencePoints.empty() && !SceneNodeAuthoring::authorReferencePoints(stage->OverridePrim(placed.path), projection, placed.referencePoints)) {
                *error = tr("USD could not author the projection's reference points on %1.").arg(QString::fromStdString(placed.path.GetString())).toStdString();

                return false;
            }
        }

        return true;
    };

    // Of the scene, the layer reads only the matches, the bindings already on their roots or, in
    // Replace mode, the bindings to the old materials, and the metadata; of the material, only
    // where it landed.
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(base, &facts);
    facts.appendBool(replacing);
    facts.appendString(replacePattern);
    facts.appendU64(retargets.size());
    for (const RetargetedBinding& retarget : retargets) {
        facts.appendString(retarget.prim.GetString());
        facts.appendString(retarget.name.GetString());
        facts.appendU64(retarget.targets.size());
        for (const PXR_NS::SdfPath& target : retarget.targets) {
            facts.appendString(target.GetString());
        }
    }
    // Replace mode authors no binding of its own, so the hidden Purpose and Strength and the
    // node's name are no part of its layer.
    if (!replacing) {
        facts.appendString(binding.bindingName);
        facts.appendString(binding.purpose.GetString());
        facts.appendString(binding.strength.GetString());
    }
    facts.appendString(binding.materialPath);
    facts.appendU64(roots.size());
    for (const RootMatches& matches : roots) {
        facts.appendString(matches.root.GetString());
        facts.appendU64(matches.paths.size());
        for (const PXR_NS::SdfPath& path : matches.paths) {
            facts.appendString(path.GetString());
        }
        facts.appendU64(matches.excludes.size());
        for (const PXR_NS::SdfPath& path : matches.excludes) {
            facts.appendString(path.GetString());
        }
        facts.appendU64(matches.existingBindings.size());
        for (const PXR_NS::TfToken& name : matches.existingBindings) {
            facts.appendString(name.GetString());
        }
    }
    facts.appendU64(instanceRoots.size());
    for (const PXR_NS::SdfPath& instanceRoot : instanceRoots) {
        facts.appendString(instanceRoot.GetString());
    }
    facts.appendU64(subsets.size());
    for (const SubsetBinding& bound : subsets) {
        facts.appendString(bound.path.GetString());
        facts.appendString(bound.familyType.GetString());
    }
    facts.appendU64(placement->prims.size());
    if (!placement->prims.empty()) {
        facts.appendString(projection.framePrimvar);
        facts.appendString(projection.referencePrimvar);
        facts.appendBool(projection.held);
        facts.appendDouble(projection.holdFrame);
        for (const PlacedPrim& placed : placement->prims) {
            facts.appendString(placed.path.GetString());
            facts.appendBool(placed.animated);
            facts.appendU64(placed.referenceDigest);
            for (const std::pair<const double, PXR_NS::GfMatrix4d>& sample : placed.matrices) {
                facts.appendDouble(sample.first);
                facts.appendBytes(sample.second.data(), 16 * sizeof(double));
            }
        }
    }
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = placement->animated;
    bool emitted = false;
    {
        const utilityProfile::Span timed("assign_material_emit", nodeName);
        emitted = emitSceneLayer(base, reads, author, outputScene, errorMessage);
    }
    if (!emitted) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (warnings.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    }

    return eStatusOK;
} // USDAssignMaterial::renderScene

// TfMakeValidIdentifier maps "A.B" and "A_B" to one name; the hash of the original keeps the
// bindings of such nodes apart.
std::string
USDAssignMaterial::getBindingName(const std::string& fullyQualifiedName)
{
    return PXR_NS::TfMakeValidIdentifier(fullyQualifiedName) + "_" + hexSuffix(fullyQualifiedName);
}

NATRON_NAMESPACE_EXIT
