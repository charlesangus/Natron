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

// The fields' meshes as one mesh: a volume of several level sets shows them all.
void
authorMeshOver(const SdfPrimSpecHandle& prim,
               const std::vector<GeoVDBDisplayMeshConstPtr>& meshes)
{
    VtVec3fArray points;
    VtVec3fArray normals;
    VtIntArray counts;
    VtIntArray indices;
    GfRange3f extent;
    for (const GeoVDBDisplayMeshConstPtr& mesh : meshes) {
        const int base = int(points.size());
        const std::size_t pointCount = mesh->points.size() / 3;
        for (std::size_t i = 0; i < pointCount; ++i) {
            const GfVec3f p(mesh->points[i * 3], mesh->points[i * 3 + 1], mesh->points[i * 3 + 2]);
            points.push_back(p);
            extent.UnionWith(p);
            normals.push_back(GfVec3f(mesh->normals[i * 3], mesh->normals[i * 3 + 1], mesh->normals[i * 3 + 2]));
        }
        counts.insert(counts.end(), mesh->faceVertexCounts.begin(), mesh->faceVertexCounts.end());
        for (int index : mesh->faceVertexIndices) {
            indices.push_back(base + index);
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

    UsdStageWeakPtr stage;
    SdfLayerHandle layer;
    TfNotice::Key key;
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
        TfNotice::Revoke(key);
        stage = UsdStageWeakPtr(next);
        if (next) {
            key = TfNotice::Register(TfCreateWeakPtr(this), &Implementation::changed, UsdStageWeakPtr(next));
        }
    }

    void addCandidates(const UsdPrim& root)
    {
        for (const UsdPrim& prim : UsdPrimRange(root)) {
            if (LevelSetFields::typeNameIgnoring(prim, layer) == volumeType()) {
                candidates.insert(prim.GetPath());
            }
        }
    }

    void rescan(const UsdStageRefPtr& stagePtr,
                bool full)
    {
        SdfPathVector paths;
        {
            std::lock_guard<std::mutex> lock(noticeMutex);
            paths.swap(resynced);
        }
        if (full) {
            candidates.clear();
            addCandidates(stagePtr->GetPseudoRoot());

            return;
        }
        std::sort(paths.begin(), paths.end());
        SdfPath::RemoveDescendentPaths(&paths);
        for (const SdfPath& path : paths) {
            if (path.IsAbsoluteRootPath()) {
                candidates.clear();
            } else {
                candidates.erase(candidates.lower_bound(path), std::find_if(candidates.lower_bound(path), candidates.end(), [&path](const SdfPath& p) {
                                     return !p.HasPrefix(path);
                                 }));
            }
            const UsdPrim prim = stagePtr->GetPrimAtPath(path);
            if (prim) {
                addCandidates(prim);
            }
        }
    }

    void forget()
    {
        TfNotice::Revoke(key);
        stage = UsdStageWeakPtr();
        layer = SdfLayerHandle();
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
    if (!_imp->edited || _imp->dirty || (_imp->adaptivity != _imp->editedAdaptivity)) {
        return true;
    }
    if (_imp->timeVarying && (_imp->timeCode != _imp->editedTime)) {
        return true;
    }

    return (_imp->pending > 0) && ((_imp->loader.getLandedCount() != _imp->editedLoads) || (_imp->mesher.getLandedCount() != _imp->editedMeshes));
}

bool
LevelSetDisplay::edit(const UsdStageRefPtr& stage,
                      const SdfLayerHandle& layer)
{
    // Overs in a layer the stage does not compose would never be drawn, yet would be counted
    // as shown.
    if (!stage || !layer || !stage->HasLocalLayer(layer)) {
        _imp->forget();

        return false;
    }
    bool changed = false;
    const bool sameStage = _imp->stage && (get_pointer(_imp->stage) == get_pointer(stage));
    const bool full = !_imp->edited || !sameStage || (layer != _imp->layer);
    if (full) {
        const bool sameLayer = (layer == _imp->layer);
        if (sameLayer && !_imp->authored.empty()) {
            const Implementation::Authoring scope(_imp.get());
            SdfChangeBlock block;
            for (const auto& entry : _imp->authored) {
                removeMeshOver(layer, entry.first);
            }
            changed = true;
        }
        _imp->authored.clear();
        _imp->layer = layer;
        if (!sameStage) {
            _imp->watch(stage);
        }
    }
    // Before anything is read, so that whatever lands or changes from here on asks for another edit.
    _imp->dirty = false;
    const U64 loads = _imp->loader.getLandedCount();
    const U64 meshes = _imp->mesher.getLandedCount();
    const double time = _imp->timeCode;
    const double adaptivity = _imp->adaptivity;
    _imp->rescan(stage, full);

    struct Shown {
        SdfPath path;
        bool ready = false;
        std::vector<GeoVDBDisplayMeshConstPtr> meshes;
    };
    std::vector<Shown> shown;
    std::vector<LevelSetFields::Field> loadRequests;
    std::vector<GeoVDBDisplayMesher::Request> meshRequests;
    bool timeVarying = false;
    for (const SdfPath& path : _imp->candidates) {
        const UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim) {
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
        for (const LevelSetFields::Field& field : volume.fields) {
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
                if (!state.meshesAuthored || (state.meshes != entry.meshes)) {
                    authorMeshOver(prim, entry.meshes);
                    state.meshes = entry.meshes;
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
