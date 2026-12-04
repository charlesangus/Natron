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

#include "DelegateSupport.h"

#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/StormVolumeDefaultMaterial.h"
#include "Engine/Nodes/Scene/VolumeFields.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <pxr/base/vt/array.h>
#include <pxr/imaging/hd/pluginRenderDelegateUniqueHandle.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/rendererPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/usdShade/input.h>
#include <pxr/usd/usdShade/tokens.h>
#include <pxr/usd/usdVol/openVDBAsset.h>
#include <pxr/usd/usdVol/volume.h>
#include <pxr/usdImaging/usdImaging/adapterRegistry.h>
#include <pxr/usdImaging/usdImaging/apiSchemaAdapter.h>
#include <pxr/usdImaging/usdImaging/primAdapter.h>

#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/Utility/UtilityAovs.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace DelegateSupport {
namespace {
    bool
    contains(const TfTokenVector& tokens,
             const TfToken& token)
    {
        return std::find(tokens.begin(), tokens.end(), token) != tokens.end();
    }

    const TfTokenVector&
    geometryTypes()
    {
        static const TfTokenVector types = { HdPrimTypeTokens->capsule, HdPrimTypeTokens->cone, HdPrimTypeTokens->cube, HdPrimTypeTokens->cylinder, HdPrimTypeTokens->mesh, HdPrimTypeTokens->tetMesh, HdPrimTypeTokens->nurbsPatch, HdPrimTypeTokens->basisCurves, HdPrimTypeTokens->nurbsCurves, HdPrimTypeTokens->particleField, HdPrimTypeTokens->plane, HdPrimTypeTokens->points, HdPrimTypeTokens->sphere, HdPrimTypeTokens->volume };

        return types;
    }

    // Only the types a delegate makes prims of to render them: geomSubset, coordSys, the render
    // settings and the like are taken by Hydra or by the prims they belong to, and a delegate not
    // listing them misses nothing.
    bool
    isChecked(const TfToken& type)
    {
        return contains(geometryTypes(), type) || contains(HdLightPrimTypeTokens(), type) || (type == HdPrimTypeTokens->lightFilter) || (type == HdPrimTypeTokens->material);
    }

    // The Hydra prim types UsdImaging's adapters for prim's type and applied API schemas make of it.
    std::set<TfToken>
    hydraTypes(const UsdPrim& prim)
    {
        std::set<TfToken> types;
        UsdImagingAdapterRegistry& registry = UsdImagingAdapterRegistry::GetInstance();
        const TfToken typeName = prim.GetTypeName();

        if (!typeName.IsEmpty() && registry.HasAdapter(typeName)) {
            const UsdImagingPrimAdapterSharedPtr adapter = registry.ConstructAdapter(typeName);
            if (adapter) {
                for (const TfToken& subprim : adapter->GetImagingSubprims(prim)) {
                    const TfToken type = adapter->GetImagingSubprimType(prim, subprim);
                    if (!type.IsEmpty()) {
                        types.insert(type);
                    }
                }
            }
        }
        for (const TfToken& applied : prim.GetAppliedSchemas()) {
            const std::string& full = applied.GetString();
            const size_t colon = full.find(':');
            const TfToken schema(full.substr(0, colon));
            const TfToken instance(colon == std::string::npos ? std::string() : full.substr(colon + 1));
            if (!registry.HasAPISchemaAdapter(schema)) {
                continue;
            }
            const UsdImagingAPISchemaAdapterSharedPtr adapter = registry.ConstructAPISchemaAdapter(schema);
            if (!adapter) {
                continue;
            }
            for (const TfToken& subprim : adapter->GetImagingSubprims(prim, instance)) {
                const TfToken type = adapter->GetImagingSubprimType(prim, subprim, instance);
                if (!type.IsEmpty()) {
                    types.insert(type);
                }
            }
        }
        if (types.empty() && !typeName.IsEmpty() && prim.HasAPI<UsdLuxLightAPI>()) {
            // A light adapter without scene-index support names no type; UsdLux's schemas and
            // Hydra's light types differ only in the first letter (SphereLight, sphereLight).
            std::string type = typeName.GetString();
            type[0] = (char)std::tolower((unsigned char)type[0]);
            types.insert(TfToken(type));
        }

        return types;
    }

    void
    appendName(std::vector<std::string>* names,
               const std::string& name)
    {
        if (std::find(names->begin(), names->end(), name) == names->end()) {
            names->push_back(name);
        }
    }

    std::string
    joinNames(const std::vector<std::string>& names)
    {
        const size_t shown = 8;
        std::string text;

        for (size_t i = 0; (i < names.size()) && (i < shown); ++i) {
            if (i) {
                text += ", ";
            }
            text += names[i];
        }
        if (names.size() > shown) {
            text += " and " + std::to_string(names.size() - shown) + " more";
        }

        return text;
    }

    void
    collectShaders(const UsdShadeShader& shader,
                   std::set<SdfPath>* visited,
                   std::vector<UsdShadeShader>* shaders)
    {
        if (!shader || !visited->insert(shader.GetPath()).second) {
            return;
        }
        shaders->push_back(shader);
        for (const UsdShadeInput& input : shader.GetInputs()) {
            for (const UsdAttribute& source : input.GetValueProducingAttributes(true)) {
                collectShaders(UsdShadeShader(source.GetPrim()), visited, shaders);
            }
        }
    }

    bool
    isCancelled(const std::atomic<bool>* cancel)
    {
        return cancel && cancel->load();
    }

    bool
    isVolumeType(const TfToken& typeName)
    {
        static const TfType volumeType = TfType::Find<UsdVolVolume>();

        return !typeName.IsEmpty() && UsdSchemaRegistry::GetTypeFromSchemaTypeName(typeName).IsA(volumeType);
    }

    // Whether a layer the stage composes authors a prim spec of a Volume type. Read from the
    // layers, without composing, so a stage with none costs no walk of its prims.
    bool
    mayHaveVolumes(const UsdStageRefPtr& stage,
                   const std::atomic<bool>* cancel)
    {
        for (const SdfLayerHandle& layer : stage->GetUsedLayers()) {
            if (isCancelled(cancel)) {
                return false;
            }
            if (!layer) {
                continue;
            }
            bool found = false;
            layer->Traverse(SdfPath::AbsoluteRootPath(), [&](const SdfPath& path) {
                TfToken typeName;
                found = found || (path.IsPrimOrPrimVariantSelectionPath() && layer->HasField(path, SdfFieldKeys->TypeName, &typeName) && isVolumeType(typeName));
            });
            if (found) {
                return true;
            }
        }

        return false;
    }

    // The path of path's prim as its prototype's first instance shows it, through every
    // prototype it is nested in; path itself when it is in none, or in one with no instance.
    SdfPath
    shownPath(const UsdStageRefPtr& stage,
              SdfPath path)
    {
        for (;;) {
            const SdfPathVector prefixes = path.GetPrefixes();
            if (prefixes.empty()) {
                return path;
            }
            const UsdPrim root = stage->GetPrimAtPath(prefixes.front());
            if (!root || !root.IsPrototype()) {
                return path;
            }
            const std::vector<UsdPrim> instances = root.GetInstances();
            if (instances.empty()) {
                return path;
            }
            path = path.ReplacePrefix(root.GetPath(), instances.front().GetPath());
        }
    }

    const char* const kNoFieldPrim = " finds no field prim for volume fields: ";
    const char* const kNoFile = " finds no file for volume fields: ";
    const char* const kUnreadable = " cannot read the OpenVDB files of volume fields: ";
    const char* const kNoGrid = " finds no grid of the given name for volume fields: ";
    const char* const kNotOpenVdb = " reads only OpenVDB volume fields, not: ";
    const char* const kRendersOnly = " renders only ";
    const char* const kSkipsFields = " volume fields and skips: ";
    const char* const kDownsamples = " shows these volume fields at a lower resolution to fit its Volume Max Texture Memory Per Field setting; raise the setting to see them in full, as a final render does: ";
    const char* const kSeveralFiles = " reads each volume's fields from one file and cannot render volumes whose fields span several: ";
    const char* const kWrongType = " renders volumes without the fields whose grid type it cannot use (";
} // anon namespace

Support
probe(const std::string& rendererId)
{
    Support support;
    HdPluginRenderDelegateUniqueHandle delegate = HdRendererPluginRegistry::GetInstance().CreateRenderDelegate(TfToken(rendererId));

    if (!delegate) {
        return support;
    }
    for (const TfTokenVector* types : { &delegate->GetSupportedSprimTypes(), &delegate->GetSupportedRprimTypes(), &delegate->GetSupportedBprimTypes() }) {
        support.primTypes.insert(support.primTypes.end(), types->begin(), types->end());
    }
    support.materialRenderContexts = delegate->GetMaterialRenderContexts();
    support.materialBindingPurpose = delegate->GetMaterialBindingPurpose();
    support.publishedAovs = publishedAovs(delegate->GetRenderStats());

    return support;
}

std::vector<std::string>
publishedAovs(const VtDictionary& stats)
{
    std::vector<std::string> out;
    const VtDictionary::const_iterator found = stats.find("aovNames");

    if (found == stats.end()) {
        return out;
    }
    const VtValue* value = &found->second;
    if (value->IsHolding<VtArray<TfToken>>()) {
        for (const TfToken& name : value->UncheckedGet<VtArray<TfToken>>()) {
            out.push_back(name.GetString());
        }
    } else if (value->IsHolding<TfTokenVector>()) {
        for (const TfToken& name : value->UncheckedGet<TfTokenVector>()) {
            out.push_back(name.GetString());
        }
    } else if (value->IsHolding<VtArray<std::string>>()) {
        const VtArray<std::string>& names = value->UncheckedGet<VtArray<std::string>>();
        out.assign(names.cbegin(), names.cend());
    } else if (value->IsHolding<std::vector<std::string>>()) {
        out = value->UncheckedGet<std::vector<std::string>>();
    }
    out.erase(std::remove(out.begin(), out.end(), std::string()), out.end());

    return out;
}

namespace {
    std::mutex&
    testAovsMutex()
    {
        static std::mutex mutex;

        return mutex;
    }

    std::map<std::string, std::vector<std::string>>&
    testAovs()
    {
        static std::map<std::string, std::vector<std::string>> aovs;

        return aovs;
    }

    // Storm's stats read a resource registry that a delegate made outside a render has not got, so
    // none is made to ask; these are the AOVs HdStRenderDelegate::GetDefaultAovDescriptor gives a
    // format. depthStencil is left out: it is depth with a stencil packed in, which only the depth
    // plane reads.
    const std::vector<std::string>&
    stormAovs()
    {
        static const std::vector<std::string> names = { "color", "depth", "primId", "instanceId", "elementId", "edgeId", "pointId", "Neye" };

        return names;
    }
} // anon namespace

std::vector<std::string>
availableAovs(const std::string& rendererId)
{
    {
        std::lock_guard<std::mutex> l(testAovsMutex());
        std::map<std::string, std::vector<std::string>>::const_iterator found = testAovs().find(rendererId);
        if (found != testAovs().end()) {
            return found->second;
        }
    }
    if (CyclesAovs::isCycles(rendererId)) {
        const std::vector<std::string>& published = CyclesAovs::support().publishedAovs;

        return published.empty() ? CyclesAovs::catalogue() : published;
    } else if (MoonRayAovs::isMoonRay(rendererId)) {
        const std::vector<std::string>& published = MoonRayAovs::publishedAovs();

        return published.empty() ? MoonRayAovs::catalogue() : published;
    } else if (RenderDelegates::isStorm(rendererId)) {
        return stormAovs();
    } else if (rendererId == kRenderDelegateUtilityId) {
        return utilityAovChecklistNames();
    }

    return std::vector<std::string>();
}

void
setAvailableAovsForTests(const std::string& rendererId,
                         const std::vector<std::string>& aovs)
{
    std::lock_guard<std::mutex> l(testAovsMutex());

    if (aovs.empty()) {
        testAovs().erase(rendererId);
    } else {
        testAovs()[rendererId] = aovs;
    }
}

std::string
warningText(const UsdStageRefPtr& stage,
            const Support& support,
            const std::string& rendererName)
{
    if (!stage || support.primTypes.empty()) {
        return std::string();
    }
    std::map<std::string, std::vector<std::string>> byType;
    std::set<SdfPath> materials;
    UsdShadeMaterialBindingAPI::BindingsCache bindings;
    UsdShadeMaterialBindingAPI::CollectionQueryCache collections;
    const TfToken purpose = support.materialBindingPurpose.IsEmpty() ? UsdShadeTokens->allPurpose : support.materialBindingPurpose;

    for (const UsdPrim& prim : stage->Traverse(UsdTraverseInstanceProxies())) {
        bool rendersGeometry = false;
        for (TfToken type : hydraTypes(prim)) {
            if (contains(support.tessellated, type)) {
                type = HdPrimTypeTokens->mesh;
            }
            if (!isChecked(type)) {
                continue;
            }
            if (!contains(support.primTypes, type)) {
                appendName(&byType[type.GetString()], prim.GetPath().GetString());
            } else if (contains(geometryTypes(), type)) {
                rendersGeometry = true;
            }
        }
        if (rendersGeometry) {
            const UsdShadeMaterial material = UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(&bindings, &collections, purpose);
            if (material) {
                materials.insert(material.GetPath());
            }
        }
    }

    std::map<std::string, std::vector<std::string>> byShader;
    std::vector<std::string> noSurface;
    TfTokenVector contexts = support.materialRenderContexts;
    contexts.push_back(UsdShadeTokens->universalRenderContext);
    const std::vector<std::string> translated = MtlxSceneIndex::registeredRenderers();
    const bool mtlxTranslated = std::find(translated.begin(), translated.end(), rendererName) != translated.end();
    const TfTokenVector mtlxContexts { TfToken("mtlx") };
    for (const SdfPath& path : materials) {
        const UsdShadeMaterial material(stage->GetPrimAtPath(path));
        const UsdShadeShader surface = material.ComputeSurfaceSource(contexts);
        const UsdShadeShader volume = material.ComputeVolumeSource(contexts);
        if (!surface && !volume) {
            // The scene index translates a MaterialX network into the delegate's own context, so a
            // material authored only for MaterialX is not missing a surface; what it cannot
            // translate is reported from the translation.
            if (mtlxTranslated && (material.ComputeSurfaceSource(mtlxContexts) || material.ComputeVolumeSource(mtlxContexts))) {
                continue;
            }
            // One with no surface or volume output at all is not authored for another renderer.
            if (!material.GetSurfaceOutputs().empty() || !material.GetVolumeOutputs().empty()) {
                appendName(&noSurface, path.GetString());
            }
            continue;
        }
        if (!support.takesShader) {
            continue;
        }
        std::set<SdfPath> visited;
        std::vector<UsdShadeShader> shaders;
        collectShaders(surface, &visited, &shaders);
        collectShaders(volume, &visited, &shaders);
        for (const UsdShadeShader& shader : shaders) {
            TfToken id;
            if (shader.GetShaderId(&id) && !id.IsEmpty() && !support.takesShader(id)) {
                appendName(&byShader[id.GetString()], path.GetString());
            }
        }
    }

    std::vector<std::string> lines;
    for (const std::pair<const std::string, std::vector<std::string>>& kind : byType) {
        lines.push_back(rendererName + " cannot render prims of type " + kind.first + ": " + joinNames(kind.second));
    }
    for (const std::pair<const std::string, std::vector<std::string>>& kind : byShader) {
        lines.push_back(rendererName + " cannot build shader " + kind.first + " in materials: " + joinNames(kind.second));
    }
    if (!noSurface.empty()) {
        lines.push_back(rendererName + " finds no surface or volume for its render contexts in materials: " + joinNames(noSurface));
    }
    std::string text;
    for (const std::string& line : lines) {
        if (!text.empty()) {
            text += '\n';
        }
        text += line;
    }

    return text;
} // warningText

VolumeLimits
VolumeLimits::moonRay()
{
    VolumeLimits limits;
    limits.singleFile = true;
    limits.fieldNames = { TfToken("density"), TfToken("emission"), TfToken("velocity") };
    // MoonRay's VdbGeometry drops the volume when its density grid is not a FloatGrid or its
    // emission grid not a Vec3SGrid; a velocity grid of another type it ignores.
    limits.gridTypes[TfToken("density")] = "float";
    limits.gridTypes[TfToken("emission")] = "vec3s";
    limits.densityFallback = true;

    return limits;
}

FieldPlan
planFields(const std::vector<FieldGrid>& fields,
           const VolumeLimits& limits)
{
    static const TfToken kDensity("density");
    static const TfToken kFloat("float");
    FieldPlan plan;
    bool hasDensity = false;
    const std::map<TfToken, std::string>::const_iterator densityType = limits.gridTypes.find(kDensity);
    std::vector<StormVolumeDefaultMaterial::Field> candidates;
    for (const FieldGrid& field : fields) {
        const std::map<TfToken, std::string>::const_iterator type = limits.gridTypes.find(field.name);
        if ((type != limits.gridTypes.end()) && !field.valueType.empty() && (field.valueType != type->second)) {
            plan.leftOut.push_back(field.name);
            continue;
        }
        if (field.name == kDensity) {
            hasDensity = true;
        }
        if (contains(limits.fieldNames, field.name)) {
            continue;
        }
        const bool fits = field.valueType.empty() || (densityType == limits.gridTypes.end()) || (field.valueType == densityType->second);
        if (fits) {
            StormVolumeDefaultMaterial::Field candidate;
            candidate.name = field.name;
            candidate.dataType = field.valueType.empty() ? TfToken() : kFloat;
            candidate.isLevelSet = field.isLevelSet;
            candidates.push_back(candidate);
        }
    }
    if (limits.densityFallback && !hasDensity) {
        plan.density = StormVolumeDefaultMaterial::chooseField(candidates);
    }

    return plan;
}

std::vector<SdfPath>
volumePrims(const UsdStageRefPtr& stage,
            const std::atomic<bool>* cancel)
{
    std::vector<SdfPath> paths;

    if (!stage || !mayHaveVolumes(stage, cancel)) {
        return paths;
    }
    // Each prototype is walked once rather than through every instance's proxies.
    const auto collect = [&](const UsdPrimRange& range) {
        for (const UsdPrim& prim : range) {
            if (isCancelled(cancel)) {
                return false;
            }
            if (prim.IsA<UsdVolVolume>()) {
                paths.push_back(shownPath(stage, prim.GetPath()));
            }
        }

        return true;
    };
    if (!collect(stage->Traverse())) {
        return paths;
    }
    for (const UsdPrim& prototype : stage->GetPrototypes()) {
        if (!collect(UsdPrimRange(prototype))) {
            break;
        }
    }

    return paths;
}

std::string
volumeWarningText(const UsdStageRefPtr& stage,
                  const std::vector<SdfPath>& volumes,
                  UsdTimeCode time,
                  const VolumeLimits& limits,
                  const std::string& rendererName,
                  const std::atomic<bool>* cancel)
{
    if (!stage || volumes.empty()) {
        return std::string();
    }
    struct FileGrids {
        bool read = false;
        std::string error;
        std::set<std::string> names;
        std::vector<VolumeFields::Grid> grids;
    };
    std::map<std::string, FileGrids> files;
    std::vector<std::string> notOpenVdb;
    std::vector<std::string> noFieldPrim;
    std::vector<std::string> noFile;
    std::vector<std::string> unreadable;
    std::vector<std::string> noGrid;
    std::vector<std::string> unnamed;
    std::vector<std::string> severalFiles;
    std::vector<std::string> wrongType;

    for (const SdfPath& path : volumes) {
        if (isCancelled(cancel)) {
            return std::string();
        }
        const UsdVolVolume volume(stage->GetPrimAtPath(path));
        if (!volume) {
            continue;
        }
        std::set<std::string> volumeFiles;
        std::vector<FieldGrid> fieldGrids;
        std::map<TfToken, std::string> gridNames;
        TfTokenVector outsideLimits;
        const auto labelOf = [&path](const TfToken& name) { return path.GetString() + " (" + name.GetString() + ")"; };
        for (const std::pair<const TfToken, SdfPath>& field : volume.GetFieldPaths()) {
            const std::string label = labelOf(field.first);
            if (!limits.fieldNames.empty() && !contains(limits.fieldNames, field.first)) {
                outsideLimits.push_back(field.first);
            }
            // A field whose grid cannot be read is weighed as one of unknown type, as the filters
            // that act on planFields() weigh it.
            fieldGrids.emplace_back();
            FieldGrid& fieldGrid = fieldGrids.back();
            fieldGrid.name = field.first;
            const UsdPrim fieldPrim = stage->GetPrimAtPath(field.second);
            if (!fieldPrim) {
                appendName(&noFieldPrim, label + ": " + field.second.GetString());
                continue;
            }
            if (!fieldPrim.IsA<UsdVolOpenVDBAsset>()) {
                appendName(&notOpenVdb, label);
                continue;
            }
            const UsdVolOpenVDBAsset asset(fieldPrim);
            SdfAssetPath filePath;
            asset.GetFilePathAttr().Get(&filePath, time);
            const std::string resolved = filePath.GetResolvedPath();
            if (resolved.empty()) {
                appendName(&noFile, label + (filePath.GetAssetPath().empty() ? std::string() : ": " + filePath.GetAssetPath()));
                continue;
            }
            volumeFiles.insert(resolved);
            FileGrids& grids = files[resolved];
            if (!grids.read) {
                if (isCancelled(cancel)) {
                    return std::string();
                }
                grids.read = true;
                std::vector<VolumeFields::Grid> read;
                if (VolumeFields::readGrids(resolved, &read, &grids.error)) {
                    for (const VolumeFields::Grid& grid : read) {
                        grids.names.insert(grid.name);
                    }
                    grids.grids.swap(read);
                }
            }
            if (!grids.error.empty()) {
                appendName(&unreadable, label + ": " + resolved);
                continue;
            }
            TfToken gridName;
            asset.GetFieldNameAttr().Get(&gridName, time);
            // With no grid named, which grid is read is the renderer's choice.
            if (!gridName.IsEmpty() && !grids.names.count(gridName.GetString())) {
                appendName(&noGrid, label + ": " + gridName.GetString() + " in " + resolved);
            }
            if (!gridName.IsEmpty()) {
                int index = -1;
                if (!asset.GetFieldIndexAttr().Get(&index, time)) {
                    index = -1;
                }
                const std::vector<const VolumeFields::Grid*> bound = VolumeFields::boundGrids(grids.grids, gridName.GetString(), index);
                if (!bound.empty()) {
                    fieldGrid.valueType = bound.front()->valueType;
                    fieldGrid.isLevelSet = (bound.front()->gridClass == "level set");
                }
            }
            gridNames[field.first] = gridName.GetString();
        }
        const FieldPlan plan = planFields(fieldGrids, limits);
        for (const TfToken& name : plan.leftOut) {
            for (const FieldGrid& fieldGrid : fieldGrids) {
                if (fieldGrid.name == name) {
                    appendName(&wrongType, labelOf(name) + ": " + gridNames[name] + " is " + fieldGrid.valueType);
                }
            }
        }
        for (const TfToken& name : outsideLimits) {
            if (name != plan.density) {
                appendName(&unnamed, labelOf(name));
            }
        }
        if (limits.singleFile && (volumeFiles.size() > 1)) {
            appendName(&severalFiles, path.GetString());
        }
    }

    std::vector<std::string> lines;
    if (!noFieldPrim.empty()) {
        lines.push_back(rendererName + kNoFieldPrim + joinNames(noFieldPrim));
    }
    if (!noFile.empty()) {
        lines.push_back(rendererName + kNoFile + joinNames(noFile));
    }
    if (!unreadable.empty()) {
        lines.push_back(rendererName + kUnreadable + joinNames(unreadable));
    }
    if (!noGrid.empty()) {
        lines.push_back(rendererName + kNoGrid + joinNames(noGrid));
    }
    if (!notOpenVdb.empty()) {
        lines.push_back(rendererName + kNotOpenVdb + joinNames(notOpenVdb));
    }
    if (!unnamed.empty()) {
        std::string names;
        for (size_t i = 0; i < limits.fieldNames.size(); ++i) {
            names += (i ? ((i + 1 == limits.fieldNames.size()) ? " and " : ", ") : "") + limits.fieldNames[i].GetString();
        }
        lines.push_back(rendererName + kRendersOnly + names + kSkipsFields + joinNames(unnamed));
    }
    if (!wrongType.empty()) {
        std::string needs;
        for (const std::pair<const TfToken, std::string>& type : limits.gridTypes) {
            needs += (needs.empty() ? "" : ", ") + type.first.GetString() + " needs " + type.second;
        }
        lines.push_back(rendererName + kWrongType + needs + "): " + joinNames(wrongType));
    }
    if (!severalFiles.empty()) {
        lines.push_back(rendererName + kSeveralFiles + joinNames(severalFiles));
    }
    std::string text;
    for (const std::string& line : lines) {
        if (!text.empty()) {
            text += '\n';
        }
        text += line;
    }

    return text;
} // volumeWarningText

double
stormTextureBytes(const VolumeFields::Grid& grid)
{
    // The grid types Storm's OpenVDB texture loader takes, each kept at its own precision.
    double bytesPerVoxel = 0.;
    if (grid.valueType == "float") {
        bytesPerVoxel = sizeof(float);
    } else if (grid.valueType == "double") {
        bytesPerVoxel = sizeof(double);
    } else if (grid.valueType == "vec3s") {
        bytesPerVoxel = 3 * sizeof(float);
    } else if (grid.valueType == "vec3d") {
        bytesPerVoxel = 3 * sizeof(double);
    }
    if (!grid.hasBounds) {
        return 0.;
    }
    // The box's size in index space, not its world extent over the voxel size, which a rotated
    // or sheared transform inflates.
    double voxels = 1.;
    for (int axis = 0; axis < 3; ++axis) {
        voxels *= std::max(grid.indexSize[axis], 0);
    }

    return voxels * bytesPerVoxel;
}

std::string
downsampleText(const UsdStageRefPtr& stage,
               const std::vector<SdfPath>& volumes,
               UsdTimeCode time,
               double limitMegabytes,
               const std::string& rendererName,
               const std::atomic<bool>* cancel)
{
    if (!stage || volumes.empty()) {
        return std::string();
    }
    const double kBytesPerMegabyte = 1048576.;
    std::map<std::string, std::vector<VolumeFields::Grid>> files;
    std::vector<std::string> over;

    for (const SdfPath& path : volumes) {
        if (isCancelled(cancel)) {
            return std::string();
        }
        const UsdVolVolume volume(stage->GetPrimAtPath(path));
        if (!volume) {
            continue;
        }
        for (const std::pair<const TfToken, SdfPath>& field : volume.GetFieldPaths()) {
            const UsdPrim fieldPrim = stage->GetPrimAtPath(field.second);
            if (!fieldPrim || !fieldPrim.IsA<UsdVolOpenVDBAsset>()) {
                continue;
            }
            const UsdVolOpenVDBAsset asset(fieldPrim);
            SdfAssetPath filePath;
            asset.GetFilePathAttr().Get(&filePath, time);
            const std::string resolved = filePath.GetResolvedPath();
            if (resolved.empty()) {
                continue;
            }
            std::map<std::string, std::vector<VolumeFields::Grid>>::iterator file = files.find(resolved);
            if (file == files.end()) {
                std::vector<VolumeFields::Grid> read;
                std::string error;
                if (isCancelled(cancel)) {
                    return std::string();
                }
                if (!VolumeFields::readGrids(resolved, &read, &error)) {
                    read.clear();
                }
                file = files.insert(std::make_pair(resolved, read)).first;
            }
            TfToken gridName;
            asset.GetFieldNameAttr().Get(&gridName, time);
            const VolumeFields::Grid* grid = nullptr;
            for (const VolumeFields::Grid& g : file->second) {
                if (gridName.IsEmpty() || (g.name == gridName.GetString())) {
                    grid = &g;
                    break;
                }
            }
            const double bytes = grid ? stormTextureBytes(*grid) : 0.;
            if (bytes <= 0.) {
                continue;
            }
            const double megabytes = bytes / kBytesPerMegabyte;
            // A field prim's own textureMemory takes the place of the delegate's setting for it.
            double limit = limitMegabytes;
            float own = 0.f;
            const UsdAttribute memory = fieldPrim.GetAttribute(TfToken("textureMemory"));
            if (memory && memory.Get(&own, time) && (own > 0.f)) {
                limit = own;
            }
            if (megabytes > limit) {
                char sizes[96];
                std::snprintf(sizes, sizeof(sizes), "needs about %.0f MB, over its limit of %.0f MB", megabytes, limit);
                appendName(&over, path.GetString() + " (" + field.first.GetString() + ") " + sizes);
            }
        }
    }
    if (over.empty()) {
        return std::string();
    }

    return rendererName + kDownsamples + joinNames(over);
}

bool
isVolumeWarningLine(const std::string& line)
{
    for (const char* phrase : { kNoFieldPrim, kNoFile, kUnreadable, kNoGrid, kNotOpenVdb, kSeveralFiles, kWrongType }) {
        if (line.find(phrase) != std::string::npos) {
            return true;
        }
    }
    const size_t rendersOnly = line.find(kRendersOnly);

    return (rendersOnly != std::string::npos) && (line.find(kSkipsFields, rendersOnly) != std::string::npos);
}

namespace {
    std::string
    joinLines(const std::vector<std::string>& lines)
    {
        std::string text;
        for (const std::string& line : lines) {
            if (!text.empty()) {
                text += '\n';
            }
            text += line;
        }

        return text;
    }
} // anon namespace

std::string
mtlxWarningText(const std::vector<MtlxMaterialReport>& reports,
                const std::string& rendererName)
{
    std::map<std::pair<std::string, std::string>, std::vector<std::string>> byNode;
    std::map<std::string, std::vector<std::string>> byReason;
    for (const MtlxMaterialReport& report : reports) {
        const std::string material = report.material.GetString();
        for (const MtlxUntranslatable& missing : report.untranslatable) {
            if (missing.nodeDef.empty()) {
                appendName(&byReason[missing.detail], material);
            } else {
                appendName(&byNode[std::make_pair(missing.nodeDef, missing.detail)], material);
            }
        }
    }
    std::vector<std::string> lines;
    for (const auto& node : byNode) {
        const std::string detail = node.first.second.empty() ? std::string() : " (" + node.first.second + ")";
        lines.push_back(rendererName + " cannot translate MaterialX node " + node.first.first + detail + " in materials: " + joinNames(node.second));
    }
    for (const auto& reason : byReason) {
        const std::string detail = reason.first.empty() ? std::string() : " (" + reason.first + ")";
        lines.push_back(rendererName + " cannot translate the MaterialX networks" + detail + " of materials: " + joinNames(reason.second));
    }

    return joinLines(lines);
}

std::string
mtlxInfoText(const std::vector<MtlxMaterialReport>& reports,
             const std::string& rendererName)
{
    std::map<std::pair<std::string, std::string>, std::vector<std::string>> byInput;
    for (const MtlxMaterialReport& report : reports) {
        const std::string material = report.material.GetString();
        for (const MtlxApproximation& approximation : report.approximations) {
            appendName(&byInput[std::make_pair(approximation.nodeDef, approximation.input)], material);
        }
    }
    std::vector<std::string> lines;
    for (const auto& input : byInput) {
        lines.push_back(rendererName + " only approximates input " + input.first.second + " of MaterialX node " + input.first.first + " in materials: " + joinNames(input.second));
    }

    return joinLines(lines);
}
} // namespace DelegateSupport

NATRON_NAMESPACE_EXIT
