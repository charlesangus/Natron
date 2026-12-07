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

#include "PaintMeshSource.h"

#include <mutex>
#include <utility>

#include <QObject>

#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/GeoPaintMeshSource.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/USDTexturePaintCache.h"
#include "Engine/SceneLoadSet.h"

NATRON_NAMESPACE_ENTER

struct PaintMeshSource::Imp {
    std::vector<PXR_NS::SdfPath> targets;
    PXR_NS::TfToken stName;
    PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default();
    std::uint64_t sceneHash = 0;
    std::uint64_t hash = 0;

    std::mutex mutex;
    std::vector<std::shared_ptr<const SceneRaster::TriangulatedMesh>> targetMeshes;
    std::shared_ptr<const std::vector<SceneRaster::TriangulatedMesh>> occluders;
    std::shared_ptr<const std::vector<SceneRaster::TriangulatedMesh>> viewMeshes;
};

PaintMeshSource::PaintMeshSource(const std::vector<PXR_NS::SdfPath>& targets,
                                 const PXR_NS::TfToken& stName,
                                 PXR_NS::UsdTimeCode time,
                                 std::uint64_t sceneHash)
    : _imp(new Imp)
{
    _imp->targets = targets;
    _imp->stName = stName;
    _imp->time = time;
    _imp->sceneHash = sceneHash;
    _imp->targetMeshes.resize(targets.size());

    ContentHasher hasher;
    hasher.appendU64(sceneHash);
    hasher.appendU64((U64)targets.size());
    for (const PXR_NS::SdfPath& path : targets) {
        hasher.appendString(path.GetString());
    }
    hasher.appendString(stName.GetString());
    hasher.appendBool(time.IsDefault());
    hasher.appendDouble(time.IsDefault() ? 0. : time.GetValue());
    _imp->hash = hasher.finalize();
}

PaintMeshSource::~PaintMeshSource()
{
}

const std::vector<PXR_NS::SdfPath>&
PaintMeshSource::targets() const
{
    return _imp->targets;
}

const PXR_NS::TfToken&
PaintMeshSource::stName() const
{
    return _imp->stName;
}

PXR_NS::UsdTimeCode
PaintMeshSource::time() const
{
    return _imp->time;
}

std::uint64_t
PaintMeshSource::hash() const
{
    return _imp->hash;
}

std::uint64_t
PaintMeshSource::sceneHash() const
{
    return _imp->sceneHash;
}

bool
PaintMeshSource::triangulate(std::size_t i,
                             std::shared_ptr<const SceneRaster::TriangulatedMesh>* mesh,
                             std::string* error) const
{
    mesh->reset();
    if (i >= _imp->targets.size()) {
        *error = "There is no target mesh " + std::to_string(i) + " to read.";

        return false;
    }
    std::lock_guard<std::mutex> lock(_imp->mutex);
    if (!_imp->targetMeshes[i]) {
        std::shared_ptr<SceneRaster::TriangulatedMesh> read = std::make_shared<SceneRaster::TriangulatedMesh>();
        if (!readTarget(i, read.get(), error)) {
            return false;
        }
        _imp->targetMeshes[i] = read;
    }
    *mesh = _imp->targetMeshes[i];

    return true;
}

bool
PaintMeshSource::prepareLayout(std::size_t i,
                               const SceneRaster::BakeArgs& args,
                               SceneRaster::UVLayout* layout,
                               std::string* error) const
{
    SceneRaster::BakeArgs bakeArgs = args;
    bakeArgs.primPath = (i < _imp->targets.size()) ? _imp->targets[i] : PXR_NS::SdfPath();
    bakeArgs.stName = _imp->stName;
    bakeArgs.time = _imp->time;
    if (!SceneRaster::validBakeSize(bakeArgs, error)) {
        return false;
    }
    std::shared_ptr<const SceneRaster::TriangulatedMesh> mesh;
    if (!triangulate(i, &mesh, error)) {
        return false;
    }

    return layout->prepare(*mesh, bakeArgs, error);
}

bool
PaintMeshSource::occluders(std::shared_ptr<const std::vector<SceneRaster::TriangulatedMesh>>* meshes,
                           std::string* error) const
{
    meshes->reset();
    std::lock_guard<std::mutex> lock(_imp->mutex);
    if (!_imp->occluders) {
        std::shared_ptr<std::vector<SceneRaster::TriangulatedMesh>> read = std::make_shared<std::vector<SceneRaster::TriangulatedMesh>>();
        if (!readOccluders(read.get(), error)) {
            return false;
        }
        _imp->occluders = read;
    }
    *meshes = _imp->occluders;

    return true;
}

bool
PaintMeshSource::viewMeshes(std::shared_ptr<const std::vector<SceneRaster::TriangulatedMesh>>* meshes,
                            std::string* error) const
{
    meshes->reset();
    std::lock_guard<std::mutex> lock(_imp->mutex);
    if (!_imp->viewMeshes) {
        std::shared_ptr<std::vector<SceneRaster::TriangulatedMesh>> read = std::make_shared<std::vector<SceneRaster::TriangulatedMesh>>();
        if (!readViewMeshes(read.get(), error)) {
            return false;
        }
        _imp->viewMeshes = read;
    }
    *meshes = _imp->viewMeshes;

    return true;
}

bool
PaintMeshSource::coveredTiles(std::set<int>* tiles,
                              std::string* error) const
{
    for (std::size_t i = 0; i < _imp->targets.size(); ++i) {
        std::shared_ptr<const SceneRaster::TriangulatedMesh> mesh;
        if (!triangulate(i, &mesh, error)) {
            return false;
        }
        SceneRaster::udimTiles(*mesh, tiles);
    }

    return true;
}

PXR_NS::GfVec3f
PaintMeshSource::constantBase(std::size_t i) const
{
    return constantBaseOf((i < _imp->targets.size()) ? _imp->targets[i] : PXR_NS::SdfPath());
}

PXR_NS::UsdStageRefPtr
PaintMeshSource::cameraStage() const
{
    return PXR_NS::UsdStageRefPtr();
}

void
PaintMeshSource::prepareLiveTextures(double /*time*/) const
{
}

bool
PaintMeshSource::open(const EffectInstancePtr& input,
                      double time,
                      ViewIdx view,
                      const std::string& pattern,
                      const PXR_NS::TfToken& stName,
                      double fps,
                      std::shared_ptr<const PaintMeshSource>* source,
                      std::string* error,
                      const EffectInstancePtr& cameraInput)
{
    source->reset();
    if (!input) {
        return true;
    }
    if (!input->producesSceneData() && input->producesGeometryData()) {
        GeoDetailConstPtr detail;
        if (input->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, view), &detail, error) != EffectInstance::eRenderRoIRetCodeOk) {
            if (error->empty()) {
                *error = QObject::tr("The input geometry could not be evaluated.").toStdString();
            }

            return false;
        }
        if (!detail || (detail->primitiveCount() == 0)) {
            return true;
        }
        ScenePayload cameraScene;
        if (cameraInput && (cameraInput->evaluateScene(EffectInstance::EvaluateSceneArgs(time, view), &cameraScene, error) != EffectInstance::eRenderRoIRetCodeOk)) {
            if (error->empty()) {
                *error = QObject::tr("The camera scene could not be evaluated.").toStdString();
            }

            return false;
        }
        std::shared_ptr<const GeoPaintMeshSource> geoSource;
        if (!GeoPaintMeshSource::create(detail, pattern, cameraScene, time, fps, stName, &geoSource, error)) {
            return false;
        }
        *source = geoSource;

        return true;
    }
    std::shared_ptr<UsdPaintMeshSource::Scene> scene = std::make_shared<UsdPaintMeshSource::Scene>();
    if (input->evaluateScene(EffectInstance::EvaluateSceneArgs(time, view), &scene->payload, error) != EffectInstance::eRenderRoIRetCodeOk) {
        if (error->empty()) {
            *error = QObject::tr("The input scene could not be evaluated.").toStdString();
        }

        return false;
    }
    if (scene->payload.isEmpty()) {
        return true;
    }
    scene->lease = SceneQueryPool::instance().borrow(scene->payload, SceneLoadSet::everything(), error);
    const PXR_NS::UsdStageRefPtr stage = scene->lease.getStage();
    if (!stage) {
        if (error->empty()) {
            *error = QObject::tr("USD could not compose the input scene.").toStdString();
        }

        return false;
    }
    const PXR_NS::UsdTimeCode timeCode(SceneOps::frameToTimeCode(scene->payload, time, fps));
    const NodePtr node = input->getNode();
    ContentHasher hasher;
    hasher.appendU64(node ? node->getHashValue() : 0);
    hasher.appendU64(scene->payload.getStackHash());

    return UsdPaintMeshSource::create(stage, timeCode, pattern, stName, hasher.finalize(), scene, source, error);
}

UsdPaintMeshSource::UsdPaintMeshSource(const PXR_NS::UsdStageRefPtr& stage,
                                       PXR_NS::UsdTimeCode time,
                                       const std::vector<PXR_NS::SdfPath>& targets,
                                       const PXR_NS::TfToken& stName,
                                       const std::string& pattern,
                                       std::uint64_t sceneHash,
                                       const std::shared_ptr<Scene>& scene)
    : PaintMeshSource(targets, stName, time, sceneHash)
    , _scene(scene)
    , _stage(stage)
    , _pattern(pattern)
{
}

UsdPaintMeshSource::~UsdPaintMeshSource()
{
}

bool
UsdPaintMeshSource::create(const PXR_NS::UsdStageRefPtr& stage,
                           PXR_NS::UsdTimeCode time,
                           const std::string& pattern,
                           const PXR_NS::TfToken& stName,
                           std::uint64_t sceneHash,
                           const std::shared_ptr<Scene>& scene,
                           std::shared_ptr<const PaintMeshSource>* source,
                           std::string* error)
{
    source->reset();
    std::vector<PXR_NS::SdfPath> targets;
    std::shared_ptr<std::vector<PXR_NS::SdfPath>> selected;
    if (!stName.IsEmpty() && stage) {
        if (!PrimSelector::validate(pattern, error)) {
            return false;
        }
        selected = std::make_shared<std::vector<PXR_NS::SdfPath>>();
        if (!SceneOps::selectPrims(stage, pattern, selected.get(), error)) {
            return false;
        }
        targets = USDTexturePaintCache::meshesWithPrimvar(stage, *selected, stName);
    }
    std::shared_ptr<UsdPaintMeshSource> created = std::make_shared<UsdPaintMeshSource>(stage, time, targets, stName, pattern, sceneHash, scene);
    created->_selected = selected;
    *source = created;

    return true;
}

const PXR_NS::UsdStageRefPtr&
UsdPaintMeshSource::stage() const
{
    return _stage;
}

PXR_NS::GfVec3f
UsdPaintMeshSource::constantBaseOf(const PXR_NS::SdfPath& path) const
{
    return USDTexturePaintCache::meshBaseColor((_stage && !path.IsEmpty()) ? _stage->GetPrimAtPath(path) : PXR_NS::UsdPrim(), time());
}

bool
UsdPaintMeshSource::resolveCamera(const SceneRaster::CameraArgs& args,
                                  PXR_NS::GfFrustum* frustum,
                                  std::string* error) const
{
    return SceneRaster::cameraFrustum(_stage, args, frustum, error);
}

PXR_NS::UsdStageRefPtr
UsdPaintMeshSource::cameraStage() const
{
    return _stage;
}

void
UsdPaintMeshSource::prepareLiveTextures(double time) const
{
    if (_scene) {
        LiveTextureStore::instance().prepare(SceneOps::getLiveTextures(_scene->payload), time);
    }
}

std::shared_ptr<const PaintMeshSource>
UsdPaintMeshSource::withTargets(const std::vector<PXR_NS::SdfPath>& targets,
                                const PXR_NS::TfToken& stName) const
{
    std::shared_ptr<UsdPaintMeshSource> source = std::make_shared<UsdPaintMeshSource>(_stage, time(), targets, stName, _pattern, sceneHash(), _scene);
    source->_selected = _selected;

    return source;
}

bool
UsdPaintMeshSource::readTarget(std::size_t i,
                               SceneRaster::TriangulatedMesh* mesh,
                               std::string* error) const
{
    return SceneRaster::triangulateMesh(_stage, targets()[i], stName(), time(), mesh, error);
}

bool
UsdPaintMeshSource::readOccluders(std::vector<SceneRaster::TriangulatedMesh>* meshes,
                                  std::string* /*error*/) const
{
    SceneRaster::readDrawnMeshes(_stage, std::vector<PXR_NS::SdfPath>(), PXR_NS::TfToken(), time(), meshes);

    return true;
}

bool
UsdPaintMeshSource::readViewMeshes(std::vector<SceneRaster::TriangulatedMesh>* meshes,
                                   std::string* error) const
{
    meshes->clear();
    if (!_stage) {
        return true;
    }
    std::vector<PXR_NS::SdfPath> selected;
    if (_selected) {
        selected = *_selected;
    } else {
        if (!PrimSelector::validate(_pattern, error)) {
            return false;
        }
        if (!SceneOps::selectPrims(_stage, _pattern, &selected, error)) {
            return false;
        }
    }
    // An empty prim list would draw every mesh; selecting nothing must show nothing.
    if (selected.empty()) {
        return true;
    }
    SceneRaster::readDrawnMeshes(_stage, selected, stName(), time(), meshes);

    return true;
}

NATRON_NAMESPACE_EXIT
