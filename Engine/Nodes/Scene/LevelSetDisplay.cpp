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

#include "LevelSetDisplay.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {

const TfToken&
volumeType()
{
    static const TfToken type("Volume");

    return type;
}

const TfToken&
meshType()
{
    static const TfToken type("Mesh");

    return type;
}

void
setAttribute(const SdfPrimSpecHandle& prim,
             const char* name,
             const SdfValueTypeName& type,
             const VtValue& value,
             SdfVariability variability = SdfVariabilityVarying)
{
    const SdfLayerHandle layer = prim->GetLayer();
    SdfAttributeSpecHandle attribute = layer->GetAttributeAtPath(prim->GetPath().AppendProperty(TfToken(name)));
    if (!attribute) {
        attribute = SdfAttributeSpec::New(prim, name, type, variability);
        if (!attribute) {
            return;
        }
    }
    // An unchanged value is left alone, so it notifies nothing.
    if (attribute->GetDefaultValue() != value) {
        attribute->SetDefaultValue(value);
    }
}

// The fields' meshes as one mesh in the volume's space: a volume of several level sets shows
// them all.
void
authorMeshOver(const SdfPrimSpecHandle& prim,
               const std::vector<GeoVDBDisplayMeshConstPtr>& meshes,
               const std::vector<GfMatrix4d>& toVolume)
{
    VtVec3fArray points;
    VtVec3fArray normals;
    VtIntArray counts;
    VtIntArray indices;
    GfRange3f extent;
    for (std::size_t m = 0; m < meshes.size(); ++m) {
        const GeoVDBDisplayMesh& mesh = *meshes[m];
        const GfMatrix4d& transform = toVolume[m];
        const bool identity = (transform == GfMatrix4d(1.));
        const GfMatrix4d normalTransform = identity ? transform : transform.GetInverse().GetTranspose();
        // A mirroring transform turns the faces inside out unless their winding is reversed too.
        const bool mirrored = !identity && (transform.GetDeterminant3() < 0.);
        const int base = int(points.size());
        const std::size_t pointCount = mesh.points.size() / 3;
        for (std::size_t i = 0; i < pointCount; ++i) {
            GfVec3f p(mesh.points[i * 3], mesh.points[i * 3 + 1], mesh.points[i * 3 + 2]);
            GfVec3f n(mesh.normals[i * 3], mesh.normals[i * 3 + 1], mesh.normals[i * 3 + 2]);
            if (!identity) {
                p = GfVec3f(transform.Transform(GfVec3d(p)));
                const GfVec3d moved = normalTransform.TransformDir(GfVec3d(n));
                const double length = moved.GetLength();
                n = (length > 0.) ? GfVec3f(moved / length) : n;
            }
            points.push_back(p);
            extent.UnionWith(p);
            normals.push_back(n);
        }
        counts.insert(counts.end(), mesh.faceVertexCounts.begin(), mesh.faceVertexCounts.end());
        if (!mirrored) {
            for (int index : mesh.faceVertexIndices) {
                indices.push_back(base + index);
            }
            continue;
        }
        std::size_t start = 0;
        for (int count : mesh.faceVertexCounts) {
            for (int k = count - 1; k >= 0; --k) {
                indices.push_back(base + mesh.faceVertexIndices[start + std::size_t(k)]);
            }
            start += std::size_t(count);
        }
    }
    VtVec3fArray bounds(2, GfVec3f(0.f));
    if (!extent.IsEmpty()) {
        bounds[0] = extent.GetMin();
        bounds[1] = extent.GetMax();
    }
    setAttribute(prim, "subdivisionScheme", SdfValueTypeNames->Token, VtValue(TfToken("none")), SdfVariabilityUniform);
    setAttribute(prim, "points", SdfValueTypeNames->Point3fArray, VtValue(points));
    setAttribute(prim, "normals", SdfValueTypeNames->Normal3fArray, VtValue(normals));
    setAttribute(prim, "faceVertexCounts", SdfValueTypeNames->IntArray, VtValue(counts));
    setAttribute(prim, "faceVertexIndices", SdfValueTypeNames->IntArray, VtValue(indices));
    // A default here outweighs the extent the volume samples in weaker layers.
    setAttribute(prim, "extent", SdfValueTypeNames->Float3Array, VtValue(bounds));
}

// Removes the over at @p path and the ancestors it leaves empty.
void
removeMeshOver(const SdfLayerHandle& layer,
               const SdfPath& path)
{
    SdfPrimSpecHandle prim = layer->GetPrimAtPath(path);
    while (prim && (prim != layer->GetPseudoRoot())) {
        const SdfPrimSpecHandle parent = prim->GetRealNameParent();
        if (!parent) {
            break;
        }
        parent->RemoveNameChild(prim);
        if ((parent == layer->GetPseudoRoot()) || (parent->GetSpecifier() != SdfSpecifierOver) || !parent->GetNameChildren().empty()
            || !parent->GetProperties().empty() || !parent->GetTypeName().IsEmpty()) {
            break;
        }
        prim = parent;
    }
}

} // namespace

struct LevelSetDisplay::Implementation
    : public TfWeakBase {
    struct Authored {
        // Null until meshes are authored: the over then retypes the prim alone.
        std::vector<GeoVDBDisplayMeshConstPtr> meshes;
        std::vector<GfMatrix4d> toVolume;
        bool meshesAuthored = false;
    };

    // Notices of the layer's own edits are not changes to draw: it is held across the change
    // block, whose end is when the stage sends them.
    struct Authoring {
        explicit Authoring(Implementation* imp)
            : _imp(imp)
        {
            _imp->authoring = true;
        }

        ~Authoring()
        {
            _imp->authoring = false;
        }

        Implementation* _imp;
    };

    LevelSetGridLoader loader;
    GeoVDBDisplayMesher mesher;

    std::atomic<double> timeCode { 0. };
    std::atomic<double> adaptivity { kGeoVDBDisplayAdaptivity };
    std::atomic<bool> dirty { true };
    std::atomic<bool> timeVarying { false };
    std::atomic<bool> authoring { false };
    std::atomic<int> surfaces { 0 };
    std::atomic<int> pending { 0 };

    // Read on the syncing thread only, but for editedTime.
    bool edited = false;
    std::atomic<double> editedTime { std::numeric_limits<double>::quiet_NaN() };
    double editedAdaptivity = kGeoVDBDisplayAdaptivity;
    U64 editedLoads = 0;
    U64 editedMeshes = 0;

    // What edit() last authored into.
    UsdStageWeakPtr stage;
    SdfLayerHandle layer;
    UsdStageWeakPtr watched;
    TfNotice::Key key;
    // The volumes prepare() last found, in scanStage ignoring scanLayer; edit() walks nothing.
    bool scanned = false;
    UsdStageWeakPtr scanStage;
    SdfLayerHandle scanLayer;
    std::set<SdfPath> candidates;
    std::map<SdfPath, Authored> authored;

    // Filled by notices on whichever thread changes the stage.
    std::mutex noticeMutex;
    SdfPathVector resynced;

    std::mutex listenerMutex;
    std::function<void()> listener;

    void changed(const UsdNotice::ObjectsChanged& notice)
    {
        if (authoring) {
            return;
        }
        bool anyResynced = false;
        {
            std::lock_guard<std::mutex> lock(noticeMutex);
            for (const SdfPath& path : notice.GetResyncedPaths()) {
                resynced.push_back(path.GetPrimPath());
                anyResynced = true;
            }
        }
        dirty = true;
        // A value changed comes with a sync, which edits anyway; prims loaded or unloaded do not.
        // The stage is changed under its owner's exclusive lock, which the listener's own edit
        // waits on: it is called from the reading thread instead.
        if (anyResynced) {
            loader.notify();
        }
    }

    void watch(const UsdStageRefPtr& next)
    {
        if (watched && (get_pointer(watched) == get_pointer(next))) {
            return;
        }
        TfNotice::Revoke(key);
        watched = UsdStageWeakPtr(next);
        scanned = false;
        if (next) {
            key = TfNotice::Register(TfCreateWeakPtr(this), &Implementation::changed, UsdStageWeakPtr(next));
        }
    }

    bool resyncPending()
    {
        std::lock_guard<std::mutex> lock(noticeMutex);

        return !resynced.empty();
    }

    void addCandidates(const UsdPrim& root,
                       const SdfLayerHandle& ignored)
    {
        for (const UsdPrim& prim : UsdPrimRange(root)) {
            if (LevelSetFields::typeNameIgnoring(prim, ignored) == volumeType()) {
                candidates.insert(prim.GetPath());
            }
        }
    }

    // Removes every over authored, from the layer they were authored in while it lives.
    bool removeAuthored()
    {
        bool removed = false;
        if (layer && !authored.empty()) {
            const Authoring scope(this);
            SdfChangeBlock block;
            for (const auto& entry : authored) {
                removeMeshOver(layer, entry.first);
            }
            removed = true;
        }
        authored.clear();

        return removed;
    }

    void forget()
    {
        TfNotice::Revoke(key);
        watched = UsdStageWeakPtr();
        stage = UsdStageWeakPtr();
        layer = SdfLayerHandle();
        scanned = false;
        scanStage = UsdStageWeakPtr();
        scanLayer = SdfLayerHandle();
        candidates.clear();
        authored.clear();
        {
            std::lock_guard<std::mutex> lock(noticeMutex);
            resynced.clear();
        }
        edited = false;
        dirty = true;
        timeVarying = false;
        surfaces = 0;
        pending = 0;
        loader.request(std::vector<LevelSetFields::Field>());
        mesher.request(std::vector<GeoVDBDisplayMesher::Request>());
    }
};

LevelSetDisplay::LevelSetDisplay()
    : _imp(new Implementation)
{
}

LevelSetDisplay::~LevelSetDisplay()
{
    TfNotice::Revoke(_imp->key);
    setListener(std::function<void()>());
}

void
LevelSetDisplay::setAdaptivity(double adaptivity)
{
    _imp->adaptivity = adaptivity;
}

bool
LevelSetDisplay::setTimeCode(double timeCode)
{
    _imp->timeCode = timeCode;

    return _imp->timeVarying && (timeCode != _imp->editedTime);
}

void
LevelSetDisplay::setListener(const std::function<void()>& listener)
{
    _imp->loader.setListener(listener);
    _imp->mesher.setListener(listener);
}

bool
LevelSetDisplay::hasPendingEdits() const
{
    if (!_imp->edited || _imp->dirty || (_imp->adaptivity != _imp->editedAdaptivity) || !_imp->scanned) {
        return true;
    }
    if (_imp->timeVarying && (_imp->timeCode != _imp->editedTime)) {
        return true;
    }

    return (_imp->pending > 0) && ((_imp->loader.getLandedCount() != _imp->editedLoads) || (_imp->mesher.getLandedCount() != _imp->editedMeshes));
}

void
LevelSetDisplay::prepare(const UsdStageRefPtr& stage,
                         const SdfLayerHandle& layer)
{
    if (!stage || !layer || !stage->HasLocalLayer(layer)) {
        return;
    }
    _imp->watch(stage);
    SdfPathVector paths;
    {
        std::lock_guard<std::mutex> lock(_imp->noticeMutex);
        paths.swap(_imp->resynced);
    }
    const bool sameScan = _imp->scanned && (get_pointer(_imp->scanStage) == get_pointer(stage)) && (layer == _imp->scanLayer);
    std::sort(paths.begin(), paths.end());
    SdfPath::RemoveDescendentPaths(&paths);
    const bool full = !sameScan || (!paths.empty() && paths.front().IsAbsoluteRootPath());
    const std::set<SdfPath> before = paths.empty() ? std::set<SdfPath>() : _imp->candidates;
    if (full) {
        _imp->candidates.clear();
        _imp->addCandidates(stage->GetPseudoRoot(), layer);
    } else {
        for (const SdfPath& path : paths) {
            const auto first = _imp->candidates.lower_bound(path);
            _imp->candidates.erase(first, std::find_if(first, _imp->candidates.end(), [&path](const SdfPath& p) {
                                       return !p.HasPrefix(path);
                                   }));
            const UsdPrim prim = stage->GetPrimAtPath(path);
            if (prim) {
                _imp->addCandidates(prim, layer);
            }
        }
    }
    _imp->scanned = true;
    _imp->scanStage = UsdStageWeakPtr(stage);
    _imp->scanLayer = layer;
    // A resync that leaves the volumes as they were owes no edit: one made later than an edit
    // marked the display dirty as it came, and one made earlier, such as the owner authoring
    // prims of its own just before edit(), left a stage that edit() then read.
    if (!sameScan || (!paths.empty() && (_imp->candidates != before))) {
        _imp->dirty = true;
    }
}

bool
LevelSetDisplay::edit(const UsdStageRefPtr& stage,
                      const SdfLayerHandle& layer)
{
    // Overs in a layer the stage does not compose would never be drawn, yet would be counted
    // as shown. What was authored before stays, and stays tracked, for a later edit() to update
    // or remove.
    if (!stage || !layer || !stage->HasLocalLayer(layer)) {
        return false;
    }
    bool changed = false;
    const bool sameStage = _imp->stage && (get_pointer(_imp->stage) == get_pointer(stage));
    if (!sameStage || (layer != _imp->layer)) {
        changed = _imp->removeAuthored();
        _imp->stage = UsdStageWeakPtr(stage);
        _imp->layer = layer;
        _imp->watch(stage);
    }
    if (!_imp->scanned || (get_pointer(_imp->scanStage) != get_pointer(stage)) || (layer != _imp->scanLayer)) {
        // Finding the volumes walks the stage, which the exclusive lock held here would keep
        // paints out of for its whole length: prepare() does it under a shared one.
        _imp->scanned = false;
        _imp->dirty = true;
        _imp->loader.notify();

        return changed;
    }
    // Before anything is read, so that whatever lands or changes from here on asks for another edit.
    _imp->dirty = false;
    const U64 loads = _imp->loader.getLandedCount();
    const U64 meshes = _imp->mesher.getLandedCount();
    const double time = _imp->timeCode;
    const double adaptivity = _imp->adaptivity;
    if (_imp->resyncPending()) {
        // What prepare() found may be stale. Only the next prepare() can tell, and it asks for
        // an edit when the volumes changed: the sync it takes is all this owes.
        _imp->loader.notify();
    }

    struct Shown {
        SdfPath path;
        bool ready = false;
        std::vector<GeoVDBDisplayMeshConstPtr> meshes;
        std::vector<GfMatrix4d> toVolume;
    };
    std::vector<Shown> shown;
    std::vector<LevelSetFields::Field> loadRequests;
    std::vector<GeoVDBDisplayMesher::Request> meshRequests;
    bool timeVarying = false;
    for (const SdfPath& path : _imp->candidates) {
        const UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim || (LevelSetFields::typeNameIgnoring(prim, layer) != volumeType())) {
            continue;
        }
        LevelSetFields::Volume volume;
        const bool levelSet = LevelSetFields::collectVolume(prim, UsdTimeCode(time), &volume);
        timeVarying = timeVarying || volume.timeVarying;
        if (!levelSet) {
            continue;
        }
        Shown entry;
        entry.path = path;
        entry.ready = true;
        bool anyGrid = false;
        bool waiting = false;
        for (std::size_t f = 0; f < volume.fields.size(); ++f) {
            const LevelSetFields::Field& field = volume.fields[f];
            bool failed = false;
            const GeoVDBGridConstPtr grid = _imp->loader.find(field, &failed);
            if (failed) {
                continue;
            }
            anyGrid = true;
            if (!grid) {
                loadRequests.push_back(field);
                waiting = true;
                continue;
            }
            GeoVDBDisplayMesher::Request request;
            request.grid = grid;
            request.adaptivity = geoVDBDisplayAdaptivity(*grid->grid(), adaptivity);
            const GeoVDBDisplayMeshConstPtr mesh = _imp->mesher.find(*grid, request.adaptivity);
            if (mesh) {
                entry.meshes.push_back(mesh);
                entry.toVolume.push_back(volume.toVolume[f]);
            } else {
                meshRequests.push_back(std::move(request));
                waiting = true;
            }
        }
        if (!anyGrid) {
            continue;
        }
        entry.ready = !waiting;
        shown.push_back(std::move(entry));
    }
    _imp->loader.request(loadRequests);
    _imp->mesher.request(meshRequests);

    int ready = 0;
    int waiting = 0;
    {
        const Implementation::Authoring scope(_imp.get());
        SdfChangeBlock block;
        std::set<SdfPath> kept;
        for (const Shown& entry : shown) {
            kept.insert(entry.path);
            const auto inserted = _imp->authored.emplace(entry.path, Implementation::Authored());
            Implementation::Authored& state = inserted.first->second;
            SdfPrimSpecHandle prim = layer->GetPrimAtPath(entry.path);
            if (!prim) {
                prim = SdfCreatePrimInLayer(layer, entry.path);
                changed = true;
            }
            if (!prim) {
                continue;
            }
            if (prim->GetTypeName() != meshType()) {
                prim->SetTypeName(meshType());
                changed = true;
            }
            if (entry.ready) {
                ++ready;
                if (!state.meshesAuthored || (state.meshes != entry.meshes) || (state.toVolume != entry.toVolume)) {
                    authorMeshOver(prim, entry.meshes, entry.toVolume);
                    state.meshes = entry.meshes;
                    state.toVolume = entry.toVolume;
                    state.meshesAuthored = true;
                    changed = true;
                }
            } else {
                ++waiting;
            }
        }
        for (auto it = _imp->authored.begin(); it != _imp->authored.end();) {
            if (kept.count(it->first)) {
                ++it;
                continue;
            }
            removeMeshOver(layer, it->first);
            it = _imp->authored.erase(it);
            changed = true;
        }
    }
    _imp->timeVarying = timeVarying;
    _imp->surfaces = ready;
    _imp->pending = waiting;
    _imp->edited = true;
    _imp->editedTime = time;
    _imp->editedAdaptivity = adaptivity;
    _imp->editedLoads = loads;
    _imp->editedMeshes = meshes;

    return changed;
}

void
LevelSetDisplay::reset()
{
    _imp->forget();
}

int
LevelSetDisplay::getSurfaceCount() const
{
    return _imp->surfaces;
}

int
LevelSetDisplay::getPendingCount() const
{
    return _imp->pending;
}

bool
LevelSetDisplay::isIdle() const
{
    return _imp->loader.isIdle() && _imp->mesher.isIdle();
}

LevelSetGridLoader&
LevelSetDisplay::loader()
{
    return _imp->loader;
}

GeoVDBDisplayMesher&
LevelSetDisplay::mesher()
{
    return _imp->mesher;
}

NATRON_NAMESPACE_EXIT
