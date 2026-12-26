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

#include "SceneRayCaster.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <tbb/task_arena.h>

#include <pxr/base/gf/bbox3d.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range3d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/notice.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/tf/weakBase.h>
#include <pxr/base/tf/weakPtr.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/usd/notice.h>
#include <pxr/usd/usd/primFlags.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/bboxCache.h>
#include <pxr/usd/usdGeom/gprim.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/pointBased.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/primvar.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xformCache.h>

#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoBVH.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {

std::atomic<U64> g_meshBuilds { 0 };

// Group trees stop splitting at this many items.
constexpr std::uint32_t kLeafItems = 4;

struct MeshGeom {
    GeoDetail detail;
    std::shared_ptr<const GeoBVH> bvh;
    bool leftHanded = false;
    U64 digest = 0;
};

using MeshGeomPtr = std::shared_ptr<const MeshGeom>;

// The latest geometry read of each mesh of one stage, shared by all its casters. Only the latest
// read of a path is kept, so memory follows the stage's geometry, not the times it was cast at.
class MeshCache {
public:
    MeshGeomPtr find(const SdfPath& path,
                     U64 digest) const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        const auto found = _meshes.find(path);

        return (found != _meshes.end() && found->second->digest == digest) ? found->second : MeshGeomPtr();
    }

    MeshGeomPtr insert(const SdfPath& path,
                       const MeshGeomPtr& geom)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        MeshGeomPtr& slot = _meshes[path];
        if (!slot || slot->digest != geom->digest) {
            slot = geom;
        }

        return slot;
    }

    void eraseUnder(const std::vector<SdfPath>& roots)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        for (auto it = _meshes.begin(); it != _meshes.end();) {
            const bool under = std::any_of(roots.begin(), roots.end(), [&](const SdfPath& root) { return it->first.HasPrefix(root); });
            it = under ? _meshes.erase(it) : std::next(it);
        }
    }

private:
    mutable std::mutex _mutex;
    std::unordered_map<SdfPath, MeshGeomPtr, SdfPath::Hash> _meshes;
};

void
appendValueHash(ContentHasher& hasher,
                const VtValue& value)
{
    hasher.appendBool(!value.IsEmpty());
    if (!value.IsEmpty()) {
        hasher.appendU64(U64(value.GetHash()));
    }
}

// Covers everything the mesh read turns into geometry, so a reuse can never return stale
// topology, uvs or normals under the same points.
U64
meshDigest(const UsdGeomMesh& mesh,
           UsdTimeCode time)
{
    ContentHasher hasher;
    VtVec3fArray points;
    mesh.GetPointsAttr().Get(&points, time);
    hasher.appendU64(U64(points.size()));
    hasher.appendBytes(points.cdata(), points.size() * sizeof(GfVec3f));
    VtIntArray counts;
    mesh.GetFaceVertexCountsAttr().Get(&counts, time);
    hasher.appendU64(U64(counts.size()));
    hasher.appendBytes(counts.cdata(), counts.size() * sizeof(int));
    VtIntArray indices;
    mesh.GetFaceVertexIndicesAttr().Get(&indices, time);
    hasher.appendU64(U64(indices.size()));
    hasher.appendBytes(indices.cdata(), indices.size() * sizeof(int));
    TfToken orientation;
    mesh.GetOrientationAttr().Get(&orientation, time);
    hasher.appendString(orientation.GetString());

    const UsdGeomPrimvar st = UsdGeomPrimvarsAPI(mesh.GetPrim()).GetPrimvar(TfToken("st"));
    VtValue stValue;
    if (st && st.HasValue()) {
        st.ComputeFlattened(&stValue, time);
        hasher.appendString(st.GetInterpolation().GetString());
    }
    appendValueHash(hasher, stValue);
    VtValue normals;
    mesh.GetNormalsAttr().Get(&normals, time);
    hasher.appendString(mesh.GetNormalsInterpolation().GetString());
    appendValueHash(hasher, normals);

    return hasher.finalize();
}

MeshGeomPtr
readMeshGeom(const UsdPrim& prim,
             UsdTimeCode time,
             U64 digest)
{
    GeoUsdReadOptions options;
    options.pathAttribute.clear();
    options.importPrimvars = "st";
    options.importAttributes.clear();
    GeoDetailBuilder builder;
    std::string error;
    if (!geoUsdReadPrim(prim, time, nullptr, options, builder, nullptr, &error)) {
        return MeshGeomPtr();
    }
    auto geom = std::make_shared<MeshGeom>();
    geom->detail = builder.finish();
    if (geom->detail.primitiveCount() == 0) {
        return MeshGeomPtr();
    }
    geom->bvh = GeoBVH::forDetail(geom->detail);
    if (!geom->bvh || geom->bvh->triangleCount() == 0) {
        return MeshGeomPtr();
    }
    TfToken orientation;
    UsdGeomMesh(prim).GetOrientationAttr().Get(&orientation, time);
    geom->leftHanded = orientation == UsdGeomTokens->leftHanded;
    geom->digest = digest;
    ++g_meshBuilds;

    return geom;
}

struct MeshSlot {
    SdfPath path;
    std::once_flag once;
    MeshGeomPtr geom;
};

enum ItemKindEnum : std::uint8_t {
    eItemKindMesh,
    eItemKindNativeInstance,
    eItemKindPointInstance,
};

struct TreeItem {
    ItemKindEnum kind = eItemKindMesh;
    // A mesh slot for a mesh, else the instance's prototype group.
    std::uint32_t target = 0;
    std::int64_t instanceIndex = -1;
    // The mesh, the native instance or the point instancer, in the namespace of the group that
    // holds the item.
    SdfPath path;
    GfMatrix4d toGroup { 1. };
    GfRange3d bounds;
};

struct TreeNode {
    GfRange3d bounds;
    std::uint32_t start = 0;
    std::uint32_t count = 0;
    // The left child is the next node.
    std::uint32_t right = 0;
};

struct TreeGroup {
    std::vector<TreeItem> items;
    std::vector<TreeNode> nodes;
    // Set for a native instance prototype: its paths are rewritten under the instance's path.
    SdfPath prototypeRoot;

    GfRange3d bounds() const
    {
        return nodes.empty() ? GfRange3d() : nodes.front().bounds;
    }
};

std::uint32_t
buildNode(TreeGroup& group,
          std::uint32_t start,
          std::uint32_t end)
{
    const std::uint32_t index = std::uint32_t(group.nodes.size());
    group.nodes.emplace_back();
    GfRange3d bounds;
    GfRange3d centroids;
    for (std::uint32_t i = start; i < end; ++i) {
        bounds.UnionWith(group.items[i].bounds);
        centroids.UnionWith(group.items[i].bounds.GetMidpoint());
    }
    group.nodes[index].bounds = bounds;
    const GfVec3d extent = centroids.GetSize();
    int axis = 0;
    for (int k = 1; k < 3; ++k) {
        if (extent[k] > extent[axis]) {
            axis = k;
        }
    }
    if (end - start <= kLeafItems || !(extent[axis] > 0.)) {
        group.nodes[index].start = start;
        group.nodes[index].count = end - start;

        return index;
    }
    const std::uint32_t middle = start + (end - start) / 2;
    std::nth_element(group.items.begin() + start, group.items.begin() + middle, group.items.begin() + end,
                     [axis](const TreeItem& a, const TreeItem& b) { return a.bounds.GetMidpoint()[axis] < b.bounds.GetMidpoint()[axis]; });
    buildNode(group, start, middle);
    const std::uint32_t right = buildNode(group, middle, end);
    group.nodes[index].right = right;

    return index;
}

bool
rayHitsBox(const GfRange3d& box,
           const GfVec3d& origin,
           const GfVec3d& direction,
           double maxT)
{
    if (box.IsEmpty()) {
        return false;
    }
    double t0 = 0.;
    double t1 = maxT;
    for (int k = 0; k < 3; ++k) {
        const double lo = box.GetMin()[k];
        const double hi = box.GetMax()[k];
        if (direction[k] == 0.) {
            if (origin[k] < lo || origin[k] > hi) {
                return false;
            }
            continue;
        }
        double a = (lo - origin[k]) / direction[k];
        double b = (hi - origin[k]) / direction[k];
        if (a > b) {
            std::swap(a, b);
        }
        t0 = std::max(t0, a);
        t1 = std::min(t1, b);
        if (t0 > t1) {
            return false;
        }
    }

    return true;
}

double
distanceToBox(const GfRange3d& box,
              const GfVec3d& point)
{
    if (box.IsEmpty()) {
        return std::numeric_limits<double>::infinity();
    }
    double squared = 0.;
    for (int k = 0; k < 3; ++k) {
        const double d = std::max({ box.GetMin()[k] - point[k], 0., point[k] - box.GetMax()[k] });
        squared += d * d;
    }

    return std::sqrt(squared);
}

GfVec3d
toVec(const std::array<double, 3>& a)
{
    return GfVec3d(a[0], a[1], a[2]);
}

std::array<double, 3>
toArray(const GfVec3d& v)
{
    return { v[0], v[1], v[2] };
}

GfVec3d
transformNormal(const GfMatrix4d& toWorld,
                const GfVec3d& normal)
{
    GfVec3d n = toWorld.GetInverse().GetTranspose().TransformDir(normal);
    const double length = n.GetLength();

    return length > 0. ? n / length : n;
}

// Interpolates a numeric attribute, on vertices, points, primitives or the detail, at a hit's
// weights. Constant primvars are read onto the detail.
bool
interpolateAttribute(const GeoDetail& detail,
                     std::string_view name,
                     int components,
                     GeoOffset primitive,
                     const std::array<GeoOffset, 3>& vertices,
                     const std::array<double, 3>& weights,
                     double* out)
{
    for (GeoAttribClassEnum cls : { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive, eGeoAttribClassDetail }) {
        const GeoAttribute* attribute = detail.findAttribute(cls, name);
        if (!attribute || !geoIsNumeric(*attribute) || attribute->tupleSize() < components) {
            continue;
        }
        double value[GeoAttribute::kMaxTupleSize];
        const std::span<double> span(value, std::size_t(attribute->tupleSize()));
        std::fill(out, out + components, 0.);
        if (cls == eGeoAttribClassPrimitive || cls == eGeoAttribClassDetail) {
            geoReadNumeric(*attribute, cls == eGeoAttribClassDetail ? 0 : std::size_t(primitive), span);
            std::copy(value, value + components, out);

            return true;
        }
        for (std::size_t c = 0; c < 3; ++c) {
            const GeoOffset element = cls == eGeoAttribClassVertex ? vertices[c] : detail.vertexPoint(vertices[c]);
            geoReadNumeric(*attribute, std::size_t(element), span);
            for (int k = 0; k < components; ++k) {
                out[k] += weights[c] * value[k];
            }
        }

        return true;
    }

    return false;
}

struct CasterKey {
    bool isDefault = false;
    double time = 0.;
    int purpose = 0;

    bool operator<(const CasterKey& other) const
    {
        return std::tie(isDefault, time, purpose) < std::tie(other.isDefault, other.time, other.purpose);
    }
};

} // namespace

class SceneRayCaster::Implementation {
public:
    Implementation(const UsdStageRefPtr& stageRef,
                   UsdTimeCode timeCode,
                   SceneCollisionPurposeEnum collisionPurpose,
                   const std::shared_ptr<MeshCache>& cache)
        : stage(stageRef)
        , time(timeCode)
        , purpose(collisionPurpose)
        , meshes(cache)
    {
    }

    void build(const UsdStageRefPtr& stageRef);

    // The stage is not pinned for a query: promoting the weak pointer races with another thread
    // releasing the stage's last reference. A query reads only what the caster holds, apart from
    // meshOf(), which checks the stage itself.
    bool live() const
    {
        return stage && !groups.empty();
    }

    struct Frame {
        const TreeItem* item = nullptr;
        // The item's path in the stage's namespace.
        SdfPath mapped;
        GfMatrix4d childToWorld { 1. };
    };

    struct Candidate {
        std::vector<Frame> frames;
        const TreeItem* mesh = nullptr;
        const MeshGeom* geom = nullptr;
        GeoBVH::Hit hit;
        GfVec3d point { 0., 0., 0. };
        double distance = std::numeric_limits<double>::infinity();
    };

    // The state of one query's walk down the groups.
    struct Walk {
        const Filter* filter = nullptr;
        std::vector<Frame> frames;

        const GfMatrix4d& groupToWorld() const
        {
            static const GfMatrix4d identity(1.);

            return frames.empty() ? identity : frames.back().childToWorld;
        }
    };

    const MeshGeom* meshOf(std::uint32_t slot) const;
    SdfPath mapPath(const SdfPath& path, const std::vector<Frame>& frames) const;
    bool enters(const TreeItem& item, const Walk& walk, SdfPath* mapped) const;
    bool meshPasses(const TreeItem& mesh, const Walk& walk) const;
    void castRay(std::uint32_t group, const GfVec3d& origin, const GfVec3d& direction, double maxT, bool all, Walk& walk, std::vector<Candidate>& out, double& nearest) const;
    void findClosest(std::uint32_t group, const GfVec3d& point, Walk& walk, Candidate& best) const;
    Hit finish(const Candidate& candidate) const;

    UsdStagePtr stage;
    UsdTimeCode time;
    SceneCollisionPurposeEnum purpose;
    std::shared_ptr<MeshCache> meshes;
    std::vector<std::unique_ptr<TreeGroup>> groups;
    std::vector<std::unique_ptr<MeshSlot>> slots;
};

namespace {

using Implementation = SceneRayCaster::Implementation;

// A prim's computed purpose, and whether the collision purpose takes geometry of it there. A
// rejected prim is still walked, since a descendant may author a purpose that is accepted.
struct PurposeState {
    UsdGeomImageable::PurposeInfo info;
    bool accepted = true;
};

struct PrototypeKey {
    SdfPath path;
    TfToken purpose;
    bool inheritable = false;
    bool accepted = true;
    bool native = false;

    bool operator<(const PrototypeKey& other) const
    {
        return std::tie(path, purpose, inheritable, accepted, native) < std::tie(other.path, other.purpose, other.inheritable, other.accepted, other.native);
    }
};

class TreeBuilder {
public:
    TreeBuilder(Implementation& imp,
                const UsdStageRefPtr& stage)
        : _imp(imp)
        , _stage(stage)
        , _xforms(imp.time)
        , _bboxes(imp.time, { UsdGeomTokens->default_, UsdGeomTokens->render, UsdGeomTokens->proxy }, true)
    {
        switch (imp.purpose) {
        case eSceneCollisionPurposeDefault:
            _preferred = UsdGeomTokens->render;
            break;
        case eSceneCollisionPurposeRender:
            _preferred = UsdGeomTokens->render;
            _fallback = UsdGeomTokens->proxy;
            break;
        case eSceneCollisionPurposeProxy:
            _preferred = UsdGeomTokens->proxy;
            _fallback = UsdGeomTokens->render;
            break;
        }
    }

    void build()
    {
        _imp.groups.emplace_back();
        std::vector<TreeItem> items;
        const UsdPrim root = _stage->GetPseudoRoot();
        walkChildren(root, root, PurposeState(), items);
        _imp.groups[0] = makeGroup(std::move(items), SdfPath());
    }

private:
    static TfToken purposeOf(const UsdPrim& prim,
                             const UsdGeomImageable::PurposeInfo& info)
    {
        return (UsdGeomImageable(prim) && info) ? info.purpose : UsdGeomTokens->default_;
    }

    static UsdGeomImageable::PurposeInfo inheritedPurposeInfo(const UsdPrim& prim)
    {
        for (UsdPrim ancestor = prim.GetParent(); ancestor && !ancestor.IsPseudoRoot(); ancestor = ancestor.GetParent()) {
            if (const UsdGeomImageable imageable = UsdGeomImageable(ancestor)) {
                return imageable.ComputePurposeInfo();
            }
        }

        return UsdGeomImageable::PurposeInfo();
    }

    static bool passesTraversal(const UsdPrim& prim)
    {
        return prim && prim.IsActive() && prim.IsLoaded() && prim.IsDefined() && !prim.IsAbstract();
    }

    GfMatrix4d relative(const UsdPrim& prim,
                        const UsdPrim& root)
    {
        if (prim == root) {
            return GfMatrix4d(1.);
        }
        if (root.IsPseudoRoot()) {
            return _xforms.GetLocalToWorldTransform(prim);
        }
        bool resets = false;

        return _xforms.ComputeRelativeTransform(prim, root, &resets);
    }

    bool holdsMeshOfPurpose(const UsdPrim& prim,
                            const TfToken& purpose)
    {
        const auto found = _holds.find(prim.GetPath());
        if (found != _holds.end()) {
            return found->second;
        }
        bool holds = false;
        for (const UsdPrim& p : UsdPrimRange(prim, UsdTraverseInstanceProxies(UsdPrimDefaultPredicate))) {
            if (p.IsA<UsdGeomMesh>() && UsdGeomImageable(p).ComputePurpose() == purpose) {
                holds = true;
                break;
            }
        }
        _holds.emplace(prim.GetPath(), holds);

        return holds;
    }

    // A prim takes the fallback purpose only where the subtree it switches purpose in has no
    // geometry of the preferred one: that is how an asset ships a proxy without a render version.
    bool purposeAccepted(const UsdPrim& prim,
                         const UsdPrim& root,
                         const UsdGeomImageable::PurposeInfo& info,
                         const PurposeState& parent)
    {
        const TfToken purpose = purposeOf(prim, info);
        if (purpose == UsdGeomTokens->default_ || purpose == _preferred) {
            return true;
        }
        if (_fallback.IsEmpty() || purpose != _fallback) {
            return false;
        }
        const TfToken parentPurpose = parent.info ? parent.info.purpose : UsdGeomTokens->default_;
        if (parentPurpose == _fallback) {
            return parent.accepted;
        }
        const UsdPrim scope = (prim == root || prim.GetParent().IsPseudoRoot()) ? prim : prim.GetParent();

        return !holdsMeshOfPurpose(scope, _preferred);
    }

    void walkChildren(const UsdPrim& parent,
                      const UsdPrim& root,
                      const PurposeState& parentState,
                      std::vector<TreeItem>& items)
    {
        std::unordered_map<SdfPath, PurposeState, SdfPath::Hash> infos;
        infos.emplace(parent.GetPath(), parentState);
        for (const UsdPrim& child : parent.GetFilteredChildren(UsdPrimDefaultPredicate)) {
            UsdPrimRange range(child, UsdPrimDefaultPredicate);
            for (UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
                const auto found = infos.find(it->GetPath().GetParentPath());
                if (found == infos.end()) {
                    it.PruneChildren();
                    continue;
                }
                PurposeState state;
                if (!visit(*it, root, found->second, items, &state)) {
                    it.PruneChildren();
                    continue;
                }
                infos.emplace(it->GetPath(), state);
            }
        }
    }

    // Adds what the prim draws to items; true when its children are to be walked.
    bool visit(const UsdPrim& prim,
               const UsdPrim& root,
               const PurposeState& parent,
               std::vector<TreeItem>& items,
               PurposeState* stateOut)
    {
        const UsdGeomImageable imageable(prim);
        PurposeState state;
        state.info = imageable ? imageable.ComputePurposeInfo(parent.info) : parent.info;
        if (imageable) {
            TfToken visibility;
            if (imageable.GetVisibilityAttr().Get(&visibility, _imp.time) && visibility == UsdGeomTokens->invisible) {
                return false;
            }
        }
        state.accepted = imageable ? purposeAccepted(prim, root, state.info, parent) : parent.accepted;
        if (prim.IsInstance()) {
            addNativeInstance(prim, root, state, items);

            return false;
        }
        if (!state.accepted && (prim.IsA<UsdGeomPointInstancer>() || prim.IsA<UsdGeomGprim>())) {
            return false;
        }
        if (prim.IsA<UsdGeomPointInstancer>()) {
            addPointInstances(prim, root, items);

            return false;
        }
        if (prim.IsA<UsdGeomMesh>()) {
            addMesh(prim, root, items);

            return false;
        }
        if (prim.IsA<UsdGeomGprim>()) {
            return false;
        }
        *stateOut = state;

        return true;
    }

    GfRange3d meshBounds(const UsdPrim& prim)
    {
        const GfRange3d range = _bboxes.ComputeUntransformedBound(prim).ComputeAlignedRange();
        if (!range.IsEmpty()) {
            return range;
        }
        VtVec3fArray points;
        UsdGeomMesh(prim).GetPointsAttr().Get(&points, _imp.time);
        VtVec3fArray extent;
        if (!points.empty() && UsdGeomPointBased::ComputeExtent(points, &extent) && extent.size() == 2) {
            return GfRange3d(GfVec3d(extent[0]), GfVec3d(extent[1]));
        }

        return GfRange3d();
    }

    std::uint32_t slotFor(const SdfPath& path)
    {
        const auto found = _slots.find(path);
        if (found != _slots.end()) {
            return found->second;
        }
        const std::uint32_t slot = std::uint32_t(_imp.slots.size());
        auto meshSlot = std::make_unique<MeshSlot>();
        meshSlot->path = path;
        _imp.slots.push_back(std::move(meshSlot));
        _slots.emplace(path, slot);

        return slot;
    }

    void addMesh(const UsdPrim& prim,
                 const UsdPrim& root,
                 std::vector<TreeItem>& items)
    {
        const GfRange3d local = meshBounds(prim);
        if (local.IsEmpty()) {
            return;
        }
        TreeItem item;
        item.kind = eItemKindMesh;
        item.target = slotFor(prim.GetPath());
        item.path = prim.GetPath();
        item.toGroup = relative(prim, root);
        item.bounds = GfBBox3d(local, item.toGroup).ComputeAlignedRange();
        items.push_back(std::move(item));
    }

    void addNativeInstance(const UsdPrim& prim,
                           const UsdPrim& root,
                           const PurposeState& state,
                           std::vector<TreeItem>& items)
    {
        const UsdPrim prototype = prim.GetPrototype();
        if (!prototype) {
            return;
        }
        const int group = prototypeGroup(prototype, state, true);
        if (group < 0) {
            return;
        }
        TreeItem item;
        item.kind = eItemKindNativeInstance;
        item.target = std::uint32_t(group);
        item.path = prim.GetPath();
        item.toGroup = relative(prim, root);
        item.bounds = GfBBox3d(_imp.groups[std::size_t(group)]->bounds(), item.toGroup).ComputeAlignedRange();
        items.push_back(std::move(item));
    }

    void addPointInstances(const UsdPrim& prim,
                           const UsdPrim& root,
                           std::vector<TreeItem>& items)
    {
        const UsdGeomPointInstancer instancer(prim);
        // The mask is applied by id below, so that instance i keeps index i.
        VtArray<GfMatrix4d> transforms;
        if (!instancer.ComputeInstanceTransformsAtTime(&transforms, _imp.time, _imp.time, UsdGeomPointInstancer::IncludeProtoXform, UsdGeomPointInstancer::IgnoreMask)) {
            return;
        }
        VtIntArray protoIndices;
        instancer.GetProtoIndicesAttr().Get(&protoIndices, _imp.time);
        SdfPathVector prototypes;
        instancer.GetPrototypesRel().GetForwardedTargets(&prototypes);
        VtInt64Array ids;
        instancer.GetIdsAttr().Get(&ids, _imp.time);
        VtInt64Array invisibleIds;
        instancer.GetInvisibleIdsAttr().Get(&invisibleIds, _imp.time);
        std::unordered_set<std::int64_t> skipped(invisibleIds.begin(), invisibleIds.end());
        SdfInt64ListOp inactiveIds;
        prim.GetMetadata(UsdGeomTokens->inactiveIds, &inactiveIds);
        for (std::int64_t id : inactiveIds.GetAppliedItems()) {
            skipped.insert(id);
        }

        std::vector<int> groups(prototypes.size(), -2);
        const GfMatrix4d instancerToGroup = relative(prim, root);
        const std::size_t count = std::min(transforms.size(), protoIndices.size());
        for (std::size_t i = 0; i < count; ++i) {
            const std::int64_t id = i < ids.size() ? ids[i] : std::int64_t(i);
            const int protoIndex = protoIndices[i];
            if (skipped.count(id) != 0 || protoIndex < 0 || std::size_t(protoIndex) >= prototypes.size()) {
                continue;
            }
            int& group = groups[std::size_t(protoIndex)];
            if (group == -2) {
                const UsdPrim prototype = _stage->GetPrimAtPath(prototypes[std::size_t(protoIndex)]);
                group = passesTraversal(prototype) ? prototypeGroup(prototype, PurposeState { inheritedPurposeInfo(prototype), true }, false) : -1;
            }
            if (group < 0) {
                continue;
            }
            TreeItem item;
            item.kind = eItemKindPointInstance;
            item.target = std::uint32_t(group);
            item.instanceIndex = std::int64_t(i);
            item.path = prim.GetPath();
            item.toGroup = transforms[i] * instancerToGroup;
            item.bounds = GfBBox3d(_imp.groups[std::size_t(group)]->bounds(), item.toGroup).ComputeAlignedRange();
            items.push_back(std::move(item));
        }
    }

    // A native prototype's children are drawn by each instance, whose transform places them; a
    // point instancer's prototype is drawn whole, its own transform included in the instance's.
    int prototypeGroup(const UsdPrim& prototype,
                       const PurposeState& inherited,
                       bool native)
    {
        const PrototypeKey key { prototype.GetPath(), inherited.info.purpose, inherited.info.isInheritable, inherited.accepted, native };
        const auto found = _prototypes.find(key);
        if (found != _prototypes.end()) {
            return found->second;
        }
        if (!_building.insert(key).second) {
            return -1;
        }
        std::vector<TreeItem> items;
        if (native) {
            walkChildren(prototype, prototype, inherited, items);
        } else {
            PurposeState state;
            if (visit(prototype, prototype, inherited, items, &state)) {
                walkChildren(prototype, prototype, state, items);
            }
        }
        _building.erase(key);
        int index = -1;
        if (!items.empty()) {
            index = int(_imp.groups.size());
            _imp.groups.push_back(makeGroup(std::move(items), native ? prototype.GetPath() : SdfPath()));
        }
        _prototypes.emplace(key, index);

        return index;
    }

    static std::unique_ptr<TreeGroup> makeGroup(std::vector<TreeItem> items,
                                                const SdfPath& prototypeRoot)
    {
        auto group = std::make_unique<TreeGroup>();
        group->items = std::move(items);
        group->prototypeRoot = prototypeRoot;
        if (!group->items.empty()) {
            group->nodes.reserve(2 * group->items.size() / kLeafItems + 1);
            buildNode(*group, 0, std::uint32_t(group->items.size()));
        }

        return group;
    }

    Implementation& _imp;
    UsdStageRefPtr _stage;
    UsdGeomXformCache _xforms;
    UsdGeomBBoxCache _bboxes;
    TfToken _preferred;
    TfToken _fallback;
    std::unordered_map<SdfPath, bool, SdfPath::Hash> _holds;
    std::unordered_map<SdfPath, std::uint32_t, SdfPath::Hash> _slots;
    std::map<PrototypeKey, int> _prototypes;
    std::set<PrototypeKey> _building;
};

} // namespace

void
SceneRayCaster::Implementation::build(const UsdStageRefPtr& stageRef)
{
    TreeBuilder(*this, stageRef).build();
}

const MeshGeom*
SceneRayCaster::Implementation::meshOf(std::uint32_t slot) const
{
    MeshSlot& s = *slots[slot];
    // Isolated: should reading the mesh wait on TBB work, the waiting thread must not take another
    // query's task, which could enter this same once and deadlock.
    std::call_once(s.once, [&]() {
        tbb::this_task_arena::isolate([&]() {
            if (!stage) {
                return;
            }
            const UsdPrim prim = stage->GetPrimAtPath(s.path);
            if (!prim) {
                return;
            }
            const U64 digest = meshDigest(UsdGeomMesh(prim), time);
            if (MeshGeomPtr cached = meshes->find(s.path, digest)) {
                s.geom = cached;

                return;
            }
            if (MeshGeomPtr read = readMeshGeom(prim, time, digest)) {
                s.geom = meshes->insert(s.path, read);
            }
        });
    });

    return s.geom.get();
}

SdfPath
SceneRayCaster::Implementation::mapPath(const SdfPath& path,
                                        const std::vector<Frame>& frames) const
{
    for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
        if (it->item->kind == eItemKindNativeInstance) {
            return path.ReplacePrefix(groups[it->item->target]->prototypeRoot, it->mapped);
        }
    }

    return path;
}

struct SceneRayCaster::Filter::Index {
    std::unordered_set<SdfPath, SdfPath::Hash> include;
    std::unordered_set<SdfPath, SdfPath::Hash> exclude;
    std::unordered_set<SdfPath, SdfPath::Hash> skipInstancesOf;
};

void
SceneRayCaster::Filter::index()
{
    auto built = std::make_shared<Index>();
    built->include.insert(include.begin(), include.end());
    built->exclude.insert(exclude.begin(), exclude.end());
    built->skipInstancesOf.insert(skipInstancesOf.begin(), skipInstancesOf.end());
    indexed = std::move(built);
}

namespace {

bool
underAny(const SdfPath& path,
         const std::vector<SdfPath>& roots,
         const std::unordered_set<SdfPath, SdfPath::Hash>* hashed)
{
    if (roots.empty()) {
        return false;
    }
    if (!hashed) {
        return std::any_of(roots.begin(), roots.end(), [&](const SdfPath& root) { return path.HasPrefix(root); });
    }
    for (SdfPath at = path; !at.IsEmpty(); at = at.GetParentPath()) {
        if (hashed->count(at) != 0) {
            return true;
        }
    }

    return false;
}

} // namespace

bool
SceneRayCaster::Implementation::enters(const TreeItem& item,
                                       const Walk& walk,
                                       SdfPath* mapped) const
{
    *mapped = mapPath(item.path, walk.frames);
    const Filter& filter = *walk.filter;
    const Filter::Index* hashed = filter.indexed.get();
    if ((item.kind == eItemKindPointInstance) && !filter.skipInstancesOf.empty()) {
        const bool skipped = hashed ? (hashed->skipInstancesOf.count(*mapped) != 0)
                                    : (std::find(filter.skipInstancesOf.begin(), filter.skipInstancesOf.end(), *mapped) != filter.skipInstancesOf.end());
        if (skipped) {
            return false;
        }
    }

    return !underAny(*mapped, filter.exclude, hashed ? &hashed->exclude : nullptr);
}

bool
SceneRayCaster::Implementation::meshPasses(const TreeItem& mesh,
                                           const Walk& walk) const
{
    const Filter& filter = *walk.filter;
    if (filter.include.empty() && filter.exclude.empty()) {
        return true;
    }
    const Filter::Index* hashed = filter.indexed.get();
    const std::unordered_set<SdfPath, SdfPath::Hash>* included = hashed ? &hashed->include : nullptr;
    const SdfPath mapped = mapPath(mesh.path, walk.frames);
    if (underAny(mapped, filter.exclude, hashed ? &hashed->exclude : nullptr)) {
        return false;
    }
    if (filter.include.empty() || underAny(mapped, filter.include, included)) {
        return true;
    }

    return std::any_of(walk.frames.begin(), walk.frames.end(), [&](const Frame& frame) { return underAny(frame.mapped, filter.include, included); });
}

void
SceneRayCaster::Implementation::castRay(std::uint32_t groupIndex,
                                        const GfVec3d& origin,
                                        const GfVec3d& direction,
                                        double maxT,
                                        bool all,
                                        Walk& walk,
                                        std::vector<Candidate>& out,
                                        double& nearest) const
{
    const TreeGroup& group = *groups[groupIndex];
    if (group.nodes.empty()) {
        return;
    }
    std::vector<std::uint32_t> stack { 0 };
    std::vector<GeoBVH::Hit> meshHits;
    while (!stack.empty()) {
        const std::uint32_t nodeIndex = stack.back();
        stack.pop_back();
        const TreeNode& node = group.nodes[nodeIndex];
        const double limit = all ? maxT : std::min(maxT, nearest);
        if (!rayHitsBox(node.bounds, origin, direction, limit)) {
            continue;
        }
        if (node.count == 0) {
            stack.push_back(node.right);
            stack.push_back(nodeIndex + 1);
            continue;
        }
        for (std::uint32_t i = node.start; i < node.start + node.count; ++i) {
            const TreeItem& item = group.items[i];
            const double itemLimit = all ? maxT : std::min(maxT, nearest);
            if (!rayHitsBox(item.bounds, origin, direction, itemLimit)) {
                continue;
            }
            double det = 0.;
            const GfMatrix4d inverse = item.toGroup.GetInverse(&det);
            if (det == 0.) {
                continue;
            }
            const GfVec3d localOrigin = inverse.Transform(origin);
            const GfVec3d localDirection = inverse.TransformDir(direction);
            if (item.kind == eItemKindMesh) {
                if (!meshPasses(item, walk)) {
                    continue;
                }
                const MeshGeom* geom = meshOf(item.target);
                if (!geom) {
                    continue;
                }
                meshHits.clear();
                if (all) {
                    geom->bvh->intersectAll(toArray(localOrigin), toArray(localDirection), maxT, meshHits);
                } else {
                    const GeoBVH::Hit hit = geom->bvh->intersect(toArray(localOrigin), toArray(localDirection), itemLimit);
                    if (hit.primitive >= 0 && hit.distance < nearest) {
                        meshHits.push_back(hit);
                    }
                }
                for (const GeoBVH::Hit& hit : meshHits) {
                    Candidate candidate;
                    candidate.frames = walk.frames;
                    candidate.mesh = &item;
                    candidate.geom = geom;
                    candidate.hit = hit;
                    candidate.distance = hit.distance;
                    if (all) {
                        out.push_back(std::move(candidate));
                    } else {
                        nearest = hit.distance;
                        out.assign(1, std::move(candidate));
                    }
                }
                continue;
            }
            Frame frame;
            if (!enters(item, walk, &frame.mapped)) {
                continue;
            }
            frame.item = &item;
            frame.childToWorld = item.toGroup * walk.groupToWorld();
            walk.frames.push_back(std::move(frame));
            castRay(item.target, localOrigin, localDirection, maxT, all, walk, out, nearest);
            walk.frames.pop_back();
        }
    }
}

void
SceneRayCaster::Implementation::findClosest(std::uint32_t groupIndex,
                                            const GfVec3d& point,
                                            Walk& walk,
                                            Candidate& best) const
{
    const TreeGroup& group = *groups[groupIndex];
    if (group.nodes.empty()) {
        return;
    }
    const GfMatrix4d groupToWorld = walk.groupToWorld();
    const bool atRoot = walk.frames.empty();
    auto worldDistance = [&](const GfRange3d& bounds) {
        return distanceToBox(atRoot ? bounds : GfBBox3d(bounds, groupToWorld).ComputeAlignedRange(), point);
    };
    std::vector<std::uint32_t> stack { 0 };
    while (!stack.empty()) {
        const std::uint32_t nodeIndex = stack.back();
        stack.pop_back();
        const TreeNode& node = group.nodes[nodeIndex];
        if (worldDistance(node.bounds) > best.distance) {
            continue;
        }
        if (node.count == 0) {
            stack.push_back(node.right);
            stack.push_back(nodeIndex + 1);
            continue;
        }
        for (std::uint32_t i = node.start; i < node.start + node.count; ++i) {
            const TreeItem& item = group.items[i];
            if (worldDistance(item.bounds) > best.distance) {
                continue;
            }
            const GfMatrix4d toWorld = item.toGroup * groupToWorld;
            if (item.kind == eItemKindMesh) {
                if (!meshPasses(item, walk)) {
                    continue;
                }
                const MeshGeom* geom = meshOf(item.target);
                if (!geom) {
                    continue;
                }
                // Searched in world space: under a non-uniform scale the nearest point in the
                // mesh's own space is not the nearest in the world.
                std::array<std::array<double, 4>, 3> toSpace;
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 4; ++c) {
                        toSpace[std::size_t(r)][std::size_t(c)] = toWorld[c][r];
                    }
                }
                const GeoBVH::Hit hit = geom->bvh->closestMapped(toSpace, toArray(point), best.distance);
                if (hit.primitive < 0) {
                    continue;
                }
                const GfVec3d world = toWorld.Transform(toVec(hit.position));
                const double distance = hit.distance;
                if (distance <= best.distance) {
                    best.frames = walk.frames;
                    best.mesh = &item;
                    best.geom = geom;
                    best.hit = hit;
                    best.point = world;
                    best.distance = distance;
                }
                continue;
            }
            Frame frame;
            if (!enters(item, walk, &frame.mapped)) {
                continue;
            }
            frame.item = &item;
            frame.childToWorld = toWorld;
            walk.frames.push_back(std::move(frame));
            findClosest(item.target, point, walk, best);
            walk.frames.pop_back();
        }
    }
}

SceneRayCaster::Hit
SceneRayCaster::Implementation::finish(const Candidate& candidate) const
{
    Hit result;
    const MeshGeom& geom = *candidate.geom;
    const GeoDetail& detail = geom.detail;
    const GfMatrix4d toWorld = candidate.mesh->toGroup * (candidate.frames.empty() ? GfMatrix4d(1.) : candidate.frames.back().childToWorld);

    result.primPath = mapPath(candidate.mesh->path, candidate.frames);
    for (const Frame& frame : candidate.frames) {
        if (frame.item->kind == eItemKindPointInstance) {
            result.instancerPath = frame.mapped;
            result.instanceIndex = frame.item->instanceIndex;
            break;
        }
    }
    result.point = candidate.point;
    result.distance = candidate.distance;
    result.faceIndex = int(candidate.hit.primitive);

    const GeoOffset primitive = detail.primitiveMap().offsetFromIndex(candidate.hit.primitive);
    std::array<GeoOffset, 3> vertices {};
    std::array<double, 3> weights {};
    if (!geom.bvh->vertexWeights(candidate.hit.primitive, candidate.hit.uv, vertices, weights)) {
        return result;
    }
    const GeoVertexRange corners = detail.primitiveVertices(primitive);
    GfVec3d triangle[3];
    for (std::size_t c = 0; c < 3; ++c) {
        result.barycentrics[int(c)] = weights[c];
        result.faceCorners[c] = int(vertices[c] - corners.start);
        triangle[c] = toVec(detail.pointPosition(detail.vertexPoint(vertices[c])));
    }

    // The triangulation may not keep the face's winding, so the face's own normal decides which
    // way the triangle's normal points.
    GfVec3d normal = GfCross(triangle[1] - triangle[0], triangle[2] - triangle[0]);
    GfVec3d newell(0., 0., 0.);
    for (GeoOffset v = 0; v < corners.count; ++v) {
        const GfVec3d a = toVec(detail.pointPosition(detail.vertexPoint(corners.start + v)));
        const GfVec3d b = toVec(detail.pointPosition(detail.vertexPoint(corners.start + (v + 1) % corners.count)));
        newell += GfCross(a, b);
    }
    if (GfDot(normal, newell) < 0.) {
        normal = -normal;
    }
    if (geom.leftHanded) {
        normal = -normal;
    }
    result.geometricNormal = transformNormal(toWorld, normal);
    result.shadingNormal = result.geometricNormal;
    double authored[3];
    if (interpolateAttribute(detail, "N", 3, primitive, vertices, weights, authored)) {
        const GfVec3d shading = transformNormal(toWorld, GfVec3d(authored[0], authored[1], authored[2]));
        if (shading.GetLength() > 0.) {
            result.shadingNormal = shading;
        }
    }
    double uv[2];
    if (interpolateAttribute(detail, "uv", 2, primitive, vertices, weights, uv)) {
        result.hasUV = true;
        result.uv = GfVec2d(uv[0], uv[1]);
    }

    return result;
}

namespace {

// One listener for every stage, never destroyed: TfNotice::Revoke() does not wait for a delivery
// already running on the writing thread, so a listener freed with its stage could be called
// after it is gone.
class CasterRegistry
    : public TfWeakBase {
public:
    static CasterRegistry& instance()
    {
        static CasterRegistry* registry = new CasterRegistry();

        return *registry;
    }

    std::shared_ptr<const SceneRayCaster> get(const UsdStageRefPtr& stage,
                                              UsdTimeCode time,
                                              SceneCollisionPurposeEnum purpose)
    {
        const UsdStage* raw = get_pointer(stage);
        const CasterKey key { time.IsDefault(), time.IsDefault() ? 0. : time.GetValue(), int(purpose) };
        // Each pass that does not return saw the stage change during its build, so the caster it
        // built may mix states and is thrown away.
        for (;;) {
            std::shared_ptr<MeshCache> meshes;
            std::shared_ptr<const SceneRayCaster> cached;
            U64 serial = 0;
            std::vector<TfNotice::Key> revoked;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                sweep(&revoked);
                const auto found = _stages.find(raw);
                if (found != _stages.end()) {
                    StageRecord& record = found->second;
                    const auto slot = record.casters.find(key);
                    if (slot != record.casters.end()) {
                        cached = slot->second.lock();
                    }
                    if (cached) {
                        record.latest[std::size_t(purpose)] = cached;
                    } else {
                        meshes = record.meshes;
                        serial = record.serial;
                    }
                }
            }
            revoke(revoked);
            if (cached) {
                return cached;
            }
            if (!meshes) {
                watch(stage);
                continue;
            }

            auto imp = std::make_unique<SceneRayCaster::Implementation>(stage, time, purpose, meshes);
            imp->build(stage);
            const std::shared_ptr<const SceneRayCaster> caster = std::make_shared<SceneRayCaster>(std::move(imp));

            std::lock_guard<std::mutex> lock(_mutex);
            const auto found = _stages.find(raw);
            if (found == _stages.end() || found->second.serial != serial) {
                continue;
            }
            StageRecord& record = found->second;
            std::weak_ptr<const SceneRayCaster>& slot = record.casters[key];
            std::shared_ptr<const SceneRayCaster> published = slot.lock();
            if (!published) {
                published = caster;
                slot = caster;
            }
            record.latest[std::size_t(purpose)] = published;
            for (auto it = record.casters.begin(); it != record.casters.end();) {
                it = it->second.expired() ? record.casters.erase(it) : std::next(it);
            }

            return published;
        }
    }

    void clear()
    {
        std::vector<TfNotice::Key> revoked;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            for (auto& entry : _stages) {
                revoked.push_back(entry.second.key);
            }
            _stages.clear();
        }
        revoke(revoked);
    }

private:
    struct StageRecord {
        UsdStagePtr stage;
        TfNotice::Key key;
        // Changes on every edit of the stage, so a caster built across an edit is not kept.
        U64 serial = 0;
        std::map<CasterKey, std::weak_ptr<const SceneRayCaster>> casters;
        // The last caster asked for under each purpose stays alive between queries, so that
        // repeated casts at one time do not rebuild the tree.
        std::array<std::shared_ptr<const SceneRayCaster>, 3> latest;
        std::shared_ptr<MeshCache> meshes;
    };

    static void revoke(std::vector<TfNotice::Key>& keys)
    {
        for (TfNotice::Key& key : keys) {
            TfNotice::Revoke(key);
        }
    }

    // The listener is registered before the stage's record exists, so no edit can land between
    // a build reading the record's serial and the listener seeing that edit.
    void watch(const UsdStageRefPtr& stage)
    {
        const UsdStage* raw = get_pointer(stage);
        TfNotice::Key noticeKey = TfNotice::Register(TfCreateWeakPtr(this), &CasterRegistry::changed, UsdStagePtr(stage));
        std::vector<TfNotice::Key> revoked;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            sweep(&revoked);
            if (_stages.find(raw) == _stages.end()) {
                StageRecord record;
                record.stage = UsdStagePtr(stage);
                record.key = noticeKey;
                record.serial = ++_serial;
                record.meshes = std::make_shared<MeshCache>();
                _stages.emplace(raw, std::move(record));
            } else {
                revoked.push_back(noticeKey);
            }
        }
        revoke(revoked);
    }

    void sweep(std::vector<TfNotice::Key>* revoked)
    {
        for (auto it = _stages.begin(); it != _stages.end();) {
            if (it->second.stage) {
                ++it;
                continue;
            }
            revoked->push_back(it->second.key);
            it = _stages.erase(it);
        }
    }

    void changed(const UsdNotice::ObjectsChanged& notice)
    {
        std::vector<SdfPath> resynced;
        for (const SdfPath& path : notice.GetResyncedPaths()) {
            resynced.push_back(path);
        }
        std::shared_ptr<const SceneRayCaster> dropped[3];
        std::lock_guard<std::mutex> lock(_mutex);
        const auto found = _stages.find(get_pointer(notice.GetStage()));
        if (found == _stages.end()) {
            return;
        }
        StageRecord& record = found->second;
        record.serial = ++_serial;
        record.casters.clear();
        for (std::size_t p = 0; p < record.latest.size(); ++p) {
            dropped[p] = std::move(record.latest[p]);
        }
        if (!resynced.empty()) {
            record.meshes->eraseUnder(resynced);
        }
    }

    std::mutex _mutex;
    std::map<const UsdStage*, StageRecord> _stages;
    U64 _serial = 0;
};

} // namespace

SceneRayCaster::SceneRayCaster(std::unique_ptr<Implementation> imp)
    : _imp(std::move(imp))
{
}

SceneRayCaster::~SceneRayCaster() = default;

std::shared_ptr<const SceneRayCaster>
SceneRayCaster::get(const UsdStageRefPtr& stage,
                    UsdTimeCode time,
                    SceneCollisionPurposeEnum purpose)
{
    if (!stage) {
        return std::make_shared<SceneRayCaster>(std::make_unique<Implementation>(stage, time, purpose, std::make_shared<MeshCache>()));
    }

    return CasterRegistry::instance().get(stage, time, purpose);
}

SceneRayCaster::Hit
SceneRayCaster::intersect(const Ray& ray,
                          const Filter& filter) const
{
    const double length = ray.direction.GetLength();
    if (!_imp->live() || !(length > 0.)) {
        return Hit();
    }
    Implementation::Walk walk;
    walk.filter = &filter;
    std::vector<Implementation::Candidate> found;
    double nearest = ray.maxDistance;
    const GfVec3d direction = ray.direction / length;
    _imp->castRay(0, ray.origin, direction, ray.maxDistance, false, walk, found, nearest);
    if (found.empty()) {
        return Hit();
    }
    found.front().point = ray.origin + direction * found.front().distance;

    return _imp->finish(found.front());
}

std::vector<SceneRayCaster::Hit>
SceneRayCaster::intersectAll(const Ray& ray,
                             const Filter& filter) const
{
    std::vector<Hit> hits;
    const double length = ray.direction.GetLength();
    if (!_imp->live() || !(length > 0.)) {
        return hits;
    }
    Implementation::Walk walk;
    walk.filter = &filter;
    std::vector<Implementation::Candidate> found;
    double nearest = ray.maxDistance;
    const GfVec3d direction = ray.direction / length;
    _imp->castRay(0, ray.origin, direction, ray.maxDistance, true, walk, found, nearest);
    std::stable_sort(found.begin(), found.end(), [](const Implementation::Candidate& a, const Implementation::Candidate& b) { return a.distance < b.distance; });
    hits.reserve(found.size());
    for (Implementation::Candidate& candidate : found) {
        candidate.point = ray.origin + direction * candidate.distance;
        hits.push_back(_imp->finish(candidate));
    }

    return hits;
}

SceneRayCaster::Hit
SceneRayCaster::closestPoint(const GfVec3d& point,
                             double maxDistance,
                             const Filter& filter) const
{
    if (!_imp->live()) {
        return Hit();
    }
    Implementation::Walk walk;
    walk.filter = &filter;
    Implementation::Candidate best;
    best.distance = maxDistance;
    _imp->findClosest(0, point, walk, best);
    if (!best.mesh) {
        return Hit();
    }

    return _imp->finish(best);
}

std::size_t
SceneRayCaster::meshCount() const
{
    return _imp->slots.size();
}

U64
SceneRayCaster::meshBuildCount()
{
    return g_meshBuilds.load();
}

void
SceneRayCaster::clearCaches()
{
    CasterRegistry::instance().clear();
}

NATRON_NAMESPACE_EXIT
