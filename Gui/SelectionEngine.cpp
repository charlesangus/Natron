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

#include "SelectionEngine.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <set>
#include <utility>
#include <vector>

#ifdef emit
#define NATRON_SELECTIONENGINE_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/legacyRenderControlInterface.h>
#include <pxr/imaging/hd/legacyTaskSchema.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/meshTopologySchema.h>
#include <pxr/imaging/hd/primOriginSchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/renderBufferSchema.h>
#include <pxr/imaging/hd/renderer.h>
#include <pxr/imaging/hd/sceneIndexPrimView.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/xformSchema.h>
#include <pxr/imaging/hdSt/tokens.h>
#include <pxr/imaging/hdx/selectionTracker.h>
#include <pxr/imaging/hdx/taskControllerSceneIndex.h>
#ifdef NATRON_SELECTIONENGINE_CPP_RESTORE_EMIT
#undef NATRON_SELECTIONENGINE_CPP_RESTORE_EMIT
#define emit
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
// The parameters of the engine's render task for the default material tag, which carry the camera,
// framing, shading and multisampling it last rendered with.
bool
beautyParams(const HdSceneIndexBaseRefPtr& controller,
             const SdfPathVector& taskPaths,
             VtValue* params)
{
    for (const SdfPath& path : taskPaths) {
        const HdLegacyTaskSchema task = HdLegacyTaskSchema::GetFromParent(controller->GetPrim(path).dataSource);
        const HdRprimCollectionDataSourceHandle collection = task.GetCollection();
        if (!collection || (collection->GetTypedValue(0.f).GetMaterialTag() != HdStMaterialTagTokens->defaultMaterialTag)) {
            continue;
        }
        const HdSampledDataSourceHandle parameters = task.GetParameters();
        if (!parameters) {
            continue;
        }
        *params = parameters->GetValue(0.f);
        if (params->IsHolding<HdxRenderTaskParams>()) {
            return true;
        }
    }

    return false;
}

struct BufferDescription {
    GfVec3i dimensions;
    HdFormat format = HdFormatInvalid;
    bool multiSampled = false;
    // HdStRenderBuffer's own, for a buffer that does not say.
    std::uint32_t sampleCount = 4;

    bool matches(const BufferDescription& other) const
    {
        return (dimensions == other.dimensions) && (multiSampled == other.multiSampled) && (sampleCount == other.sampleCount);
    }
};

bool
bufferDescription(const HdSceneIndexBaseRefPtr& controller,
                  const SdfPath& path,
                  BufferDescription* description)
{
    const HdRenderBufferSchema buffer = HdRenderBufferSchema::GetFromParent(controller->GetPrim(path).dataSource);
    const HdVec3iDataSourceHandle dimensionsSource = buffer.GetDimensions();
    const HdFormatDataSourceHandle formatSource = buffer.GetFormat();

    if (!dimensionsSource || !formatSource) {
        return false;
    }
    description->dimensions = dimensionsSource->GetTypedValue(0.f);
    description->format = formatSource->GetTypedValue(0.f);
    if (const HdBoolDataSourceHandle multiSampled = buffer.GetMultiSampled()) {
        description->multiSampled = multiSampled->GetTypedValue(0.f);
    }
    if (const HdContainerDataSourceHandle container = buffer.GetContainer()) {
        if (const HdTypedSampledDataSource<std::uint32_t>::Handle count = HdTypedSampledDataSource<std::uint32_t>::Cast(container->Get(HdStRenderBufferTokens->stormMsaaSampleCount))) {
            description->sampleCount = count->GetTypedValue(0.f);
        }
    }

    return (description->format != HdFormatInvalid) && (description->dimensions[0] > 0) && (description->dimensions[1] > 0);
}
// The instancer the prim is drawn by, empty when it is not instanced. Storm takes the first of
// instancedBy only.
SdfPath
instancerOf(const HdContainerDataSourceHandle& dataSource)
{
    if (const HdPathArrayDataSourceHandle paths = HdInstancedBySchema::GetFromParent(dataSource).GetPaths()) {
        const VtArray<SdfPath> instancers = paths->GetTypedValue(0.f);
        if (!instancers.empty()) {
            return instancers.cfront();
        }
    }

    return SdfPath();
}

bool
entrySelects(const InstanceSelector::Entry& entry,
             int index)
{
    if (entry.all) {
        return true;
    }
    // split() leaves the ranges sorted and disjoint.
    const std::vector<InstanceSelector::IndexRange>::const_iterator after = std::upper_bound(entry.ranges.begin(), entry.ranges.end(), std::int64_t(index), [](std::int64_t value, const InstanceSelector::IndexRange& range) { return value < range.first; });

    return (after != entry.ranges.begin()) && (index <= std::prev(after)->last);
}

// The Hydra instancers drawing the point instancer at stagePath under the prototypes of the
// instancer at path, which hold the copies of it that instancer draws.
void
instancerCopies(const HdSceneIndexBaseRefPtr& scene,
                const SdfPath& path,
                const SdfPath& stagePath,
                std::set<SdfPath>* copies)
{
    const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(scene->GetPrim(path).dataSource);
    const HdPathArrayDataSourceHandle prototypes = topology.GetPrototypes();
    if (!prototypes) {
        return;
    }
    for (const SdfPath& prototype : prototypes->GetTypedValue(0.f)) {
        for (const SdfPath& descendant : HdSceneIndexPrimView(scene, prototype)) {
            const HdSceneIndexPrim prim = scene->GetPrim(descendant);
            if ((prim.primType == HdPrimTypeTokens->instancer) && (HdPrimOriginSchema::GetFromParent(prim.dataSource).GetOriginPath(HdPrimOriginSchemaTokens->scenePath) == stagePath)) {
                copies->insert(descendant);
            }
        }
    }
}
} // anonymous namespace

SelectionEngine::SelectionEngine(const Parameters& parameters)
    : SelectionEngine(SceneSelectionTasks::Arming(), parameters)
{
}

// The Arming outlives the base's construction, during which the renderer's scene index chain is
// built and the plugin runs.
SelectionEngine::SelectionEngine(SceneSelectionTasks::Arming&& arming,
                                 const Parameters& parameters)
    : UsdImagingGLEngine(parameters)
    , _tasks(arming.take())
{
    if (_taskControllerSceneIndex) {
        _armedController = HdSceneIndexBasePtr(get_pointer(_taskControllerSceneIndex));
    }
}

SelectionEngine::~SelectionEngine()
{
}

bool
SelectionEngine::hasSelectionPass() const
{
    return bool(_tasks) && bool(_renderer) && bool(_taskControllerSceneIndex) && bool(_armedController) && (get_pointer(_armedController) == static_cast<HdSceneIndexBase*>(get_pointer(_taskControllerSceneIndex)));
}

void
SelectionEngine::setSelection(const SdfPathVector& selection)
{
    _roots.clear();
    _roots.reserve(selection.size());
    for (const SdfPath& path : selection) {
        if (path.IsAbsolutePath() && path.IsPrimPath()) {
            _roots.push_back(path.ReplacePrefix(SdfPath::AbsoluteRootPath(), _sceneDelegateId));
        }
    }
    std::sort(_roots.begin(), _roots.end());
    _roots.erase(std::unique(_roots.begin(), _roots.end()), _roots.end());
    _selectionChanged = true;
}

bool
SelectionEngine::renderSelection(const UsdImagingGLRenderParams& params)
{
    if (!hasSelectionPass() || _roots.empty()) {
        return false;
    }
    const HdSceneIndexBaseRefPtr controller = _taskControllerSceneIndex;
    VtValue base;
    if (!beautyParams(controller, _taskControllerSceneIndex->GetRenderingTaskPaths(), &base)) {
        return false;
    }
    BufferDescription color;
    BufferDescription depth;
    if (!bufferDescription(controller, _taskControllerSceneIndex->GetRenderBufferPath(HdAovTokens->color), &color) || !bufferDescription(controller, _taskControllerSceneIndex->GetRenderBufferPath(HdAovTokens->depth), &depth) || !color.matches(depth)) {
        return false;
    }

    if (_selectionChanged || (_renderCollection != _selectedFrom)) {
        HdRprimCollection collection = _renderCollection;
        collection.SetRootPaths(_roots);
        _tasks->setSelection(collection);
        _selectedFrom = _renderCollection;
        _selectionChanged = false;
    }
    TfTokenVector renderTags;
    _ComputeRenderTags(params, &renderTags);

    _tasks->setSize(color.dimensions, color.format, depth.format, color.multiSampled, color.sampleCount);
    _tasks->setRenderTags(renderTags);
    _tasks->setRenderParams(base.UncheckedGet<HdxRenderTaskParams>());
    _tasks->beginPass();
    _Execute(params, _tasks->getTaskPaths());

    return _tasks->hasDrawn();
}

HgiTextureHandle
SelectionEngine::bufferTexture(const SdfPath& path) const
{
    if (!hasSelectionPass()) {
        return HgiTextureHandle();
    }
    HdLegacyRenderControlInterface* const control = _renderer->GetLegacyRenderControl();
    HdRenderBuffer* const buffer = control ? control->GetRenderBuffer(path) : nullptr;
    if (!buffer) {
        return HgiTextureHandle();
    }
    const VtValue resource = buffer->GetResource(false);

    return resource.IsHolding<HgiTextureHandle>() ? resource.UncheckedGet<HgiTextureHandle>() : HgiTextureHandle();
}

HgiTextureHandle
SelectionEngine::colorTexture() const
{
    return _tasks ? bufferTexture(_tasks->getColorBufferPath()) : HgiTextureHandle();
}

HgiTextureHandle
SelectionEngine::depthTexture() const
{
    return _tasks ? bufferTexture(_tasks->getDepthBufferPath()) : HgiTextureHandle();
}

bool
SelectionEngine::testComponentIntersection(const TfToken& pickTarget,
                                           const TfToken& resolveMode,
                                           const GfVec2i& resolution,
                                           const GfMatrix4d& viewMatrix,
                                           const GfMatrix4d& projectionMatrix,
                                           const UsdPrim& root,
                                           const UsdImagingGLRenderParams& params,
                                           HdxPickHitVector* hits,
                                           const SdfPathVector& excluded)
{
    if (!_renderer || !_taskControllerSceneIndex) {
        return false;
    }
    HdLegacyRenderControlInterface* const renderControl = _renderer->GetLegacyRenderControl();
    if (!renderControl) {
        return false;
    }
    PrepareBatch(root, params);
    _UpdateHydraCollection(&_intersectCollection, { root.GetPath().ReplacePrefix(SdfPath::AbsoluteRootPath(), _sceneDelegateId) }, params);
    _PrepareRender(params);
    HdxPickTaskContextParams context;
    context.pickTarget = pickTarget;
    context.resolveMode = resolveMode;
    context.resolution = resolution;
    context.viewMatrix = viewMatrix;
    context.projectionMatrix = projectionMatrix;
    context.clipPlanes = params.clipPlanes;
    context.collection = _intersectCollection;
    if (!excluded.empty()) {
        SdfPathVector paths;
        for (const SdfPath& path : excluded) {
            paths.push_back(path.ReplacePrefix(SdfPath::AbsoluteRootPath(), _sceneDelegateId));
        }
        context.collection.SetExcludePaths(paths);
    }
    context.outHits = hits;
    renderControl->SetTaskContextData(HdxPickTokens->pickParams, VtValue(context));
    _Execute(params, _taskControllerSceneIndex->GetPickingTaskPaths());

    return !hits->empty();
}

void
SelectionEngine::setComponentSelection(const HdSelectionSharedPtr& selection)
{
    if (_selTracker) {
        _selTracker->SetSelection(selection);
    }
}

bool
SelectionEngine::getDrawnMesh(const SdfPath& path,
                              VtVec3fArray* points,
                              GfMatrix4d* toWorld,
                              VtIntArray* faceCounts,
                              VtIntArray* faceIndices) const
{
    const HdSceneIndexBaseRefPtr scene = sceneInput();
    if (!scene || path.IsEmpty()) {
        return false;
    }
    const HdSceneIndexPrim prim = scene->GetPrim(path);
    if ((prim.primType != HdPrimTypeTokens->mesh) || !prim.dataSource) {
        return false;
    }
    const HdMeshTopologySchema topology = HdMeshSchema::GetFromParent(prim.dataSource).GetTopology();
    const HdIntArrayDataSourceHandle counts = topology.GetFaceVertexCounts();
    const HdIntArrayDataSourceHandle indices = topology.GetFaceVertexIndices();
    const HdSampledDataSourceHandle pointsSource = HdPrimvarsSchema::GetFromParent(prim.dataSource).GetPrimvar(HdPrimvarsSchemaTokens->points).GetPrimvarValue();
    if (!counts || !indices || !pointsSource) {
        return false;
    }
    const VtValue value = pointsSource->GetValue(0.f);
    if (!value.IsHolding<VtVec3fArray>()) {
        return false;
    }
    *points = value.UncheckedGet<VtVec3fArray>();
    *faceCounts = counts->GetTypedValue(0.f);
    *faceIndices = indices->GetTypedValue(0.f);
    // The scene the renderer is given places each prim relative to its parent.
    GfMatrix4d world(1.);
    for (SdfPath at = path; !at.IsEmpty(); at = at.GetParentPath()) {
        const HdSceneIndexPrim above = (at == path) ? prim : scene->GetPrim(at);
        const HdXformSchema xform = HdXformSchema::GetFromParent(above.dataSource);
        if (const HdMatrixDataSourceHandle matrix = xform.GetMatrix()) {
            world = world * matrix->GetTypedValue(0.f);
        }
        const HdBoolDataSourceHandle resets = xform.GetResetXformStack();
        if ((resets && resets->GetTypedValue(0.f)) || at.IsAbsoluteRootPath()) {
            break;
        }
    }
    *toWorld = world;

    return true;
}

std::vector<HdInstancerContext>
SelectionEngine::instancerContexts(const HdxPickHitVector& hits) const
{
    const HdSceneIndexBaseRefPtr scene = sceneInput();
    if (!scene || hits.empty()) {
        return std::vector<HdInstancerContext>(hits.size());
    }
    std::vector<HdInstancerContext> contexts;
    contexts.reserve(hits.size());
    for (const HdxPrimOriginInfo& origin : HdxPrimOriginInfo::FromPickHits(scene, hits)) {
        contexts.push_back(origin.ComputeInstancerContext());
    }
    contexts.resize(hits.size());

    return contexts;
}

HdSceneIndexBaseRefPtr
SelectionEngine::sceneInput() const
{
    return _tasks ? _tasks->getSceneInput() : HdSceneIndexBaseRefPtr();
}

bool
SelectionEngine::testInstanceIntersection(const TfToken& resolveMode,
                                          const GfVec2i& resolution,
                                          const GfMatrix4d& viewMatrix,
                                          const GfMatrix4d& projectionMatrix,
                                          const UsdPrim& root,
                                          const UsdImagingGLRenderParams& params,
                                          IntersectionResultVector* results)
{
    const HdSceneIndexBaseRefPtr scene = sceneInput();
    HdxPickHitVector hits;
    if (!scene || !testComponentIntersection(HdxPickTokens->pickPrimsAndInstances, resolveMode, resolution, viewMatrix, projectionMatrix, root, params, &hits)) {
        return false;
    }
    const std::vector<HdxPrimOriginInfo> origins = HdxPrimOriginInfo::FromPickHits(scene, hits);
    for (std::size_t i = 0; i < hits.size(); ++i) {
        IntersectionResult result;
        result.hitPrimPath = origins[i].GetFullPath();
        result.instancerContext = origins[i].ComputeInstancerContext();
        if (!result.instancerContext.empty()) {
            result.hitInstancerPath = result.instancerContext.back().first;
        }
        result.hitPoint = hits[i].worldSpaceHitPoint;
        result.hitNormal = hits[i].worldSpaceHitNormal;
        result.hitInstanceIndex = hits[i].instanceIndex;
        results->push_back(result);
    }

    return !results->empty();
}

bool
SelectionEngine::addInstanceHighlight(const std::vector<InstanceSelector::Entry>& entries,
                                      HdSelection* selection) const
{
    const HdSceneIndexBaseRefPtr scene = sceneInput();
    if (!scene) {
        return false;
    }
    // The Hydra instancers drawing a selected point instancer, with what is selected of it.
    std::map<SdfPath, const InstanceSelector::Entry*> selected;
    for (const InstanceSelector::Entry& entry : entries) {
        if (!SdfPath::IsValidPathString(entry.path)) {
            continue;
        }
        const SdfPath stagePath(entry.path);
        if (!stagePath.IsAbsolutePath() || !stagePath.IsPrimPath()) {
            continue;
        }
        const SdfPath path = stagePath.ReplacePrefix(SdfPath::AbsoluteRootPath(), _sceneDelegateId);
        std::set<SdfPath> copies;
        if (scene->GetPrim(path).primType == HdPrimTypeTokens->instancer) {
            copies.insert(path);
        }
        // A point instancer inside a prototype is drawn by copies under the prototypes of an
        // instancer above it.
        for (SdfPath outer = path.GetParentPath(); !outer.IsEmpty() && !outer.IsAbsoluteRootPath(); outer = outer.GetParentPath()) {
            if (scene->GetPrim(outer).primType == HdPrimTypeTokens->instancer) {
                instancerCopies(scene, outer, stagePath, &copies);
            }
        }
        for (const SdfPath& copy : copies) {
            selected[copy] = &entry;
        }
    }

    bool added = false;
    std::set<SdfPath> visited;
    for (const std::pair<const SdfPath, const InstanceSelector::Entry*>& instancer : selected) {
        const HdPathArrayDataSourceHandle prototypes = HdInstancerTopologySchema::GetFromParent(scene->GetPrim(instancer.first).dataSource).GetPrototypes();
        if (!prototypes) {
            continue;
        }
        for (const SdfPath& prototype : prototypes->GetTypedValue(0.f)) {
            for (const SdfPath& rprimPath : HdSceneIndexPrimView(scene, prototype)) {
                const HdSceneIndexPrim rprim = scene->GetPrim(rprimPath);
                if (rprim.primType.IsEmpty() || (rprim.primType == HdPrimTypeTokens->instancer) || !visited.insert(rprimPath).second) {
                    continue;
                }
                // The instancers drawing the rprim, innermost first, and the positions in each
                // instancer's arrays of what it instances. Storm numbers an rprim's instances with
                // the innermost position varying fastest.
                std::vector<const InstanceSelector::Entry*> levelEntries;
                std::vector<VtIntArray> levels;
                SdfPath child = rprimPath;
                HdContainerDataSourceHandle childSource = rprim.dataSource;
                for (SdfPath parent = instancerOf(childSource); !parent.IsEmpty(); parent = instancerOf(childSource)) {
                    const HdContainerDataSourceHandle parentSource = scene->GetPrim(parent).dataSource;
                    levels.push_back(HdInstancerTopologySchema::GetFromParent(parentSource).ComputeInstanceIndicesForProto(child));
                    const std::map<SdfPath, const InstanceSelector::Entry*>::const_iterator found = selected.find(parent);
                    levelEntries.push_back((found == selected.end()) ? nullptr : found->second);
                    child = parent;
                    childSource = parentSource;
                }
                std::size_t total = 1;
                for (const VtIntArray& level : levels) {
                    total *= level.size();
                }
                if (levels.empty() || (total == 0)) {
                    continue;
                }
                std::vector<bool> chosen(total, false);
                std::size_t stride = 1;
                for (std::size_t l = 0; l < levels.size(); ++l) {
                    const std::size_t count = levels[l].size();
                    if (levelEntries[l]) {
                        for (std::size_t p = 0; p < count; ++p) {
                            if (!entrySelects(*levelEntries[l], levels[l].cdata()[p])) {
                                continue;
                            }
                            for (std::size_t block = 0; block < total; block += stride * count) {
                                for (std::size_t r = 0; r < stride; ++r) {
                                    chosen[block + p * stride + r] = true;
                                }
                            }
                        }
                    }
                    stride *= count;
                }
                VtIntArray indices;
                for (std::size_t i = 0; i < total; ++i) {
                    if (chosen[i]) {
                        indices.push_back(int(i));
                    }
                }
                if (!indices.empty()) {
                    selection->AddInstance(HdSelection::HighlightModeSelect, rprimPath, indices);
                    added = true;
                }
            }
        }
    }

    return added;
}

void
SelectionEngine::applyStageEdits(const UsdImagingGLRenderParams& params)
{
    if (!_renderer || !_isPopulated) {
        return;
    }
    _PreSetTime(params);
}

NATRON_NAMESPACE_EXIT
