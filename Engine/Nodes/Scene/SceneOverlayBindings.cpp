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

#include "SceneOverlayBindings.h"

#include <map>
#include <set>
#include <tuple>

#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDProject3D.h"

NATRON_NAMESPACE_ENTER

namespace SceneOverlayBindings {
namespace {
    // The URI of every version of source's texture starts with this.
    std::string
    uriPrefix(const LiveTextureSource& source)
    {
        const std::string uri = LiveTextureSource::makeUri(source.nodeName, source.layer, 0);

        return uri.substr(0, uri.rfind('=') + 1);
    }

    // The source of texture's uri, the one of the node texture names among those of one image.
    const LiveTextureSource*
    findSource(const std::vector<std::pair<std::string, const LiveTextureSource*>>& prefixes,
               const std::string& uri,
               const PXR_NS::UsdPrim& texture)
    {
        std::string consumerName;
        int inputNb = -1;
        const bool marked = SceneNodeAuthoring::readLiveTextureMark(texture, &consumerName, &inputNb);
        const LiveTextureSource* first = nullptr;
        for (const std::pair<std::string, const LiveTextureSource*>& prefix : prefixes) {
            if (uri.compare(0, prefix.first.size(), prefix.first) != 0) {
                continue;
            }
            if (!marked || ((prefix.second->consumerName == consumerName) && (prefix.second->inputNb == inputNb))) {
                return prefix.second;
            }
            if (!first) {
                first = prefix.second;
            }
        }

        return first;
    }

    bool
    connectedShader(const PXR_NS::UsdShadeInput& input,
                    PXR_NS::UsdShadeShader* shader)
    {
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;

        if (!input || !input.GetConnectedSource(&source, &sourceName, &sourceType)) {
            return false;
        }
        *shader = PXR_NS::UsdShadeShader(source.GetPrim());

        return bool(*shader);
    }

    // The primvar a texture's st reads, through any UsdTransform2d between them; empty when it
    // reads none.
    std::string
    getTexturePrimvar(const PXR_NS::UsdShadeShader& texture,
                      PXR_NS::UsdTimeCode time)
    {
        PXR_NS::UsdShadeShader shader;
        PXR_NS::UsdShadeInput input = texture.GetInput(PXR_NS::TfToken("st"));
        // Bounded: a connection cycle would otherwise never end.
        for (int depth = 0; depth < 16; ++depth) {
            if (!connectedShader(input, &shader)) {
                return std::string();
            }
            PXR_NS::TfToken id;
            shader.GetShaderId(&id);
            if (id == PXR_NS::TfToken("UsdTransform2d")) {
                input = shader.GetInput(PXR_NS::TfToken("in"));
                continue;
            }
            const PXR_NS::UsdShadeInput varname = shader.GetInput(PXR_NS::TfToken("varname"));
            std::string name;
            if (varname) {
                PXR_NS::VtValue value;
                if (varname.Get(&value, time)) {
                    if (value.IsHolding<std::string>()) {
                        name = value.UncheckedGet<std::string>();
                    } else if (value.IsHolding<PXR_NS::TfToken>()) {
                        name = value.UncheckedGet<PXR_NS::TfToken>().GetString();
                    }
                }
            }

            return name;
        }

        return std::string();
    }

    PXR_NS::UsdShadeMaterial
    getMaterialOf(const PXR_NS::UsdPrim& shader)
    {
        for (PXR_NS::UsdPrim prim = shader.GetParent(); prim; prim = prim.GetParent()) {
            if (prim.IsA<PXR_NS::UsdShadeMaterial>()) {
                return PXR_NS::UsdShadeMaterial(prim);
            }
        }

        return PXR_NS::UsdShadeMaterial();
    }

    template <typename T>
    bool
    getInput(const PXR_NS::UsdShadeShader& shader,
             const char* name,
             PXR_NS::UsdTimeCode time,
             T* value)
    {
        const PXR_NS::UsdShadeInput input = shader.GetInput(PXR_NS::TfToken(name));

        return input && input.Get(value, time);
    }

    template <typename T>
    bool
    getCustomData(const PXR_NS::UsdPrim& prim,
                  const char* key,
                  T* value)
    {
        const PXR_NS::VtValue data = prim.GetCustomDataByKey(PXR_NS::TfToken(key));

        if (!data.IsHolding<T>()) {
            return false;
        }
        *value = data.UncheckedGet<T>();

        return true;
    }

    HydraRender::FitModeEnum
    toFitMode(int value)
    {
        return (value == (int)HydraRender::eFitModeHorizontal) ? HydraRender::eFitModeHorizontal
            : (value == (int)HydraRender::eFitModeVertical)    ? HydraRender::eFitModeVertical
                                                               : HydraRender::eFitModeFill;
    }

    // False when surface is not the Storm surface whose plate texture is.
    bool
    readProjection(const PXR_NS::UsdShadeShader& surface,
                   const PXR_NS::UsdShadeShader& texture,
                   PXR_NS::UsdTimeCode time,
                   SceneOverlayBinding* binding)
    {
        PXR_NS::UsdShadeShader plate;
        if (!connectedShader(surface.GetInput(PXR_NS::TfToken("plate")), &plate) || (plate.GetPath() != texture.GetPath())) {
            return false;
        }
        const PXR_NS::UsdPrim prim = surface.GetPrim();
        binding->kind = SceneOverlayBinding::eKindProjection;
        getInput(surface, kUSDProject3DInputProjectionSpace, time, &binding->projectionSpace);
        getInput(surface, "projectOn", time, &binding->projectOn);
        int flag = 0;
        if (getInput(surface, "clip", time, &flag)) {
            binding->clipNearFar = (flag != 0);
        }
        if (getInput(surface, "crop", time, &flag)) {
            binding->crop = (flag != 0);
        }
        getInput(surface, kUSDProject3DInputPlateTransform, time, &binding->plateTransform);
        const bool hasMatrix = getInput(surface, kUSDProject3DInputWorldToProjector, time, &binding->worldToProjector);
        getInput(surface, kUSDProject3DInputProjectorOrigin, time, &binding->projectorOrigin);
        binding->projectorResolved = hasMatrix && (binding->worldToProjector != PXR_NS::GfMatrix4d(0.));

        int fit = (int)HydraRender::eFitModeFill;
        getCustomData(prim, kUSDProject3DDataFitMode, &fit);
        getCustomData(prim, kUSDProject3DDataCamera, &binding->cameraPath);
        binding->held = getCustomData(prim, kUSDProject3DDataHold, &binding->holdFrame);
        const PXR_NS::UsdAttribute deferred = prim.GetAttribute(PXR_NS::TfToken(kUSDProject3DAttrCamera));
        std::string deferredPath;
        if (deferred && deferred.Get(&deferredPath) && !deferredPath.empty()) {
            binding->cameraPath = deferredPath;
            binding->cameraOnStage = true;
            const PXR_NS::UsdAttribute deferredFit = prim.GetAttribute(PXR_NS::TfToken(kUSDProject3DAttrCameraFit));
            if (deferredFit) {
                deferredFit.Get(&fit);
            }
        }
        binding->fitMode = toFitMode(fit);

        SceneGeometryProjection geometry;
        if (SceneNodeAuthoring::readGeometryProjection(getMaterialOf(prim).GetPrim(), &geometry)) {
            binding->framePrimvar = geometry.framePrimvar;
        }

        return true;
    }

    struct Candidate {
        std::tuple<std::string, std::string, int, std::string> key;
        SceneOverlayBinding binding;
    };
} // anonymous namespace

SceneOverlayBindingList
list(const ScenePayload& payload,
     const PXR_NS::UsdStageRefPtr& stage,
     PXR_NS::UsdTimeCode time)
{
    SceneOverlayBindingList result;
    if (!stage) {
        return result;
    }
    const LiveTextureSourceList sources = SceneOps::getLiveTextures(payload);
    if (sources.empty()) {
        return result;
    }
    std::vector<std::pair<std::string, const LiveTextureSource*>> prefixes;
    prefixes.reserve(sources.size());
    for (const LiveTextureSource& source : sources) {
        if (!source.nodeName.empty()) {
            prefixes.push_back(std::make_pair(uriPrefix(source), &source));
        }
    }

    const PXR_NS::TfToken uvTexture("UsdUVTexture");
    const PXR_NS::TfToken fileName("file");
    std::vector<Candidate> candidates;
    std::set<std::tuple<std::string, std::string, int, std::string>> keys;
    std::vector<PXR_NS::UsdPrim> meshes;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse(PXR_NS::UsdTraverseInstanceProxies())) {
        if (prim.IsA<PXR_NS::UsdGeomMesh>()) {
            meshes.push_back(prim);
            continue;
        }
        if (!prim.IsA<PXR_NS::UsdShadeShader>()) {
            continue;
        }
        // The Cycles and MoonRay copies of the plate show the same image through the same camera.
        const PXR_NS::VtValue mark = prim.GetCustomDataByKey(PXR_NS::TfToken(kSceneProjectionNetworkMark));
        if (mark.IsHolding<bool>() && mark.UncheckedGet<bool>()) {
            continue;
        }
        const PXR_NS::UsdShadeShader texture(prim);
        PXR_NS::TfToken id;
        if (!texture.GetShaderId(&id) || (id != uvTexture)) {
            continue;
        }
        PXR_NS::SdfAssetPath file;
        const PXR_NS::UsdShadeInput fileInput = texture.GetInput(fileName);
        if (!fileInput || !fileInput.Get(&file, time)) {
            continue;
        }
        const LiveTextureSource* source = findSource(prefixes, file.GetAssetPath(), prim);
        const PXR_NS::UsdShadeMaterial material = source ? getMaterialOf(prim) : PXR_NS::UsdShadeMaterial();
        if (!material) {
            continue;
        }
        SceneOverlayBinding binding;
        binding.source = source->node;
        binding.sourceName = source->nodeName;
        binding.consumer = source->consumer;
        binding.inputNb = source->inputNb;
        binding.material = material.GetPath();
        binding.texture = prim.GetPath();
        const PXR_NS::UsdShadeShader surface = material.ComputeSurfaceSource();
        if (SceneNodeAuthoring::isProjectionShader(surface)) {
            if (!readProjection(surface, texture, time, &binding)) {
                continue;
            }
        } else {
            binding.kind = SceneOverlayBinding::eKindUv;
            binding.primvar = getTexturePrimvar(texture, time);
            if (binding.primvar.empty()) {
                continue;
            }
        }
        std::tuple<std::string, std::string, int, std::string> key(binding.material.GetString(), uriPrefix(*source), (int)binding.kind, binding.primvar);
        if (keys.insert(key).second) {
            candidates.push_back(Candidate { key, binding });
        }
    }
    if (candidates.empty()) {
        return result;
    }

    std::map<PXR_NS::SdfPath, std::vector<std::size_t>> byMaterial;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        byMaterial[candidates[i].binding.material].push_back(i);
    }
    PXR_NS::UsdShadeMaterialBindingAPI::BindingsCache bindings;
    PXR_NS::UsdShadeMaterialBindingAPI::CollectionQueryCache collections;
    for (const PXR_NS::UsdPrim& mesh : meshes) {
        const PXR_NS::UsdShadeMaterial bound = PXR_NS::UsdShadeMaterialBindingAPI(mesh).ComputeBoundMaterial(&bindings, &collections);
        const std::map<PXR_NS::SdfPath, std::vector<std::size_t>>::const_iterator found = bound ? byMaterial.find(bound.GetPath()) : byMaterial.end();
        if (found == byMaterial.end()) {
            continue;
        }
        for (std::size_t i : found->second) {
            candidates[i].binding.prims.push_back(mesh.GetPath());
        }
    }
    result.reserve(candidates.size());
    for (Candidate& candidate : candidates) {
        result.push_back(std::move(candidate.binding));
    }

    return result;
} // list

SceneOverlayBindingList
list(const ScenePayload& payload,
     const SceneLoadSetPtr& loadSet,
     PXR_NS::UsdTimeCode time,
     std::string* errorMessage)
{
    if (SceneOps::getLiveTextures(payload).empty()) {
        return SceneOverlayBindingList();
    }
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, loadSet, errorMessage);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        return SceneOverlayBindingList();
    }

    return list(payload, stage, time);
}
} // namespace SceneOverlayBindings

NATRON_NAMESPACE_EXIT
