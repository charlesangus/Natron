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
#include "MoonRayVolumeFields.h"

#include <algorithm>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/hash.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/imaging/hd/containerDataSourceEditor.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialConnectionSchema.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialNodeParameterSchema.h>
#include <pxr/imaging/hd/materialNodeSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/schemaTypeDefs.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/volumeFieldBindingSchema.h>
#include <pxr/imaging/hd/volumeFieldSchema.h>
#include <pxr/imaging/hd/xformSchema.h>
#include <pxr/usd/sdf/assetPath.h>

#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/VolumeFields.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace MoonRayVolumeFields {
namespace {
    // The plugInfo displayName of hdMoonray's renderer plugin, which is what the registry keys
    // renderers by.
    const char kMoonRayDisplayName[] = "Moonray";

    const SdfPath&
    getScopePath()
    {
        static const SdfPath path("/__NatronMoonRayDefaults");

        return path;
    }

    // The value type and class of the grid schema's field reads; valueType stays empty when its
    // file cannot be read or holds no such grid.
    void
    readGrid(const HdVolumeFieldSchema& schema,
             DelegateSupport::FieldGrid* field)
    {
        const HdAssetPathDataSourceHandle filePath = schema.GetFilePath();
        const HdTokenDataSourceHandle fieldName = schema.GetFieldName();
        if (!filePath || !fieldName) {
            return;
        }
        const SdfAssetPath asset = filePath->GetTypedValue(0.f);
        const std::string& path = asset.GetResolvedPath().empty() ? asset.GetAssetPath() : asset.GetResolvedPath();
        if (path.empty()) {
            return;
        }
        std::vector<VolumeFields::Grid> grids;
        std::string error;
        if (!VolumeFields::readGridsCached(path, &grids, &error)) {
            return;
        }
        const HdIntDataSourceHandle fieldIndex = schema.GetFieldIndex();
        const std::vector<const VolumeFields::Grid*> bound = VolumeFields::boundGrids(grids, fieldName->GetTypedValue(0.f).GetString(), fieldIndex ? fieldIndex->GetTypedValue(0.f) : -1);
        if (bound.empty()) {
            return;
        }
        field->valueType = bound.front()->valueType;
        field->isLevelSet = (bound.front()->gridClass == "level set");
    }

    HdDataSourceBaseHandle
    parameter(const VtValue& value)
    {
        return HdMaterialNodeParameterSchema::Builder().SetValue(HdRetainedSampledDataSource::New(value)).Build();
    }

    // hdMoonray's default volume shader, a BaseVolume with its defaults, but for an emission colour
    // of white for the emission grid to show through.
    HdContainerDataSourceHandle
    buildEmissionMaterial()
    {
        const SdfPath shader = getEmissionMaterialPath().AppendChild(TfToken("volume"));
        const TfToken params[] = { TfToken("emission_color"), TfToken("emission_intensity") };
        const HdDataSourceBaseHandle values[] = { parameter(VtValue(GfVec3f(1.f))), parameter(VtValue(1.f)) };
        const HdDataSourceBaseHandle node = HdMaterialNodeSchema::Builder()
                                                .SetNodeIdentifier(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("BaseVolume")))
                                                .SetParameters(HdRetainedContainerDataSource::New(2, params, values))
                                                .Build();
        const TfToken volume = HdMaterialSchemaTokens->volume;
        const HdDataSourceBaseHandle terminal = HdMaterialConnectionSchema::Builder()
                                                    .SetUpstreamNodePath(HdRetainedTypedSampledDataSource<TfToken>::New(shader.GetToken()))
                                                    .SetUpstreamNodeOutputName(HdRetainedTypedSampledDataSource<TfToken>::New(volume))
                                                    .Build();
        const HdDataSourceBaseHandle network = HdMaterialNetworkSchema::Builder()
                                                   .SetNodes(HdRetainedContainerDataSource::New(shader.GetToken(), node))
                                                   .SetTerminals(HdRetainedContainerDataSource::New(volume, terminal))
                                                   .Build();
        const TfToken context("moonray");

        return HdRetainedContainerDataSource::New(HdMaterialSchema::GetSchemaToken(), HdMaterialSchema::BuildRetained(1, &context, &network));
    }

    bool
    hasBinding(const HdContainerDataSourceHandle& primSource)
    {
        const HdMaterialBindingsSchema bindings = HdMaterialBindingsSchema::GetFromParent(primSource);
        if (!bindings) {
            return false;
        }
        for (const TfToken& purpose : bindings.GetContainer()->GetNames()) {
            const HdPathDataSourceHandle material = bindings.GetMaterialBinding(purpose).GetPath();
            if (material && !material->GetTypedValue(0.f).IsEmpty()) {
                return true;
            }
        }

        return false;
    }

    HdContainerDataSourceHandle
    buildEmissionBindings()
    {
        // Every purpose, as the binding resolution may come before or after this filter.
        const TfToken purposes[] = { HdMaterialBindingsSchemaTokens->allPurpose, HdTokens->preview, HdTokens->full };
        const HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder()
                                                   .SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(getEmissionMaterialPath()))
                                                   .Build();
        const HdDataSourceBaseHandle bindings[] = { binding, binding, binding };

        return HdMaterialBindingsSchema::BuildRetained(3, purposes, bindings);
    }

    const std::string&
    getCopyPrefix()
    {
        static const std::string prefix("__natronBoundVolume_");

        return prefix;
    }

    const TfToken&
    getVdbGeometryToken()
    {
        static const TfToken token("openvdb_geometry");

        return token;
    }

    const TfToken&
    getTextureToken()
    {
        static const TfToken token("texture");

        return token;
    }

    // What a bound-volume map's texture is set to for the load state hashed as state.
    std::string
    getLoadKey(size_t state)
    {
        return "natron-bound-volume:" + TfStringPrintf("%016zx", state);
    }

    VtValue
    parameterValue(const HdMaterialNodeSchema& node,
                   const TfToken& name)
    {
        const HdMaterialNodeParameterContainerSchema parameters = node.GetParameters();
        if (!parameters) {
            return VtValue();
        }
        const HdSampledDataSourceHandle value = parameters.Get(name).GetValue();

        return value ? value->GetValue(0.f) : VtValue();
    }

    bool
    isUnset(const VtValue& value)
    {
        if (value.IsEmpty()) {
            return true;
        }
        if (value.IsHolding<std::string>()) {
            return value.UncheckedGet<std::string>().empty();
        }
        if (value.IsHolding<TfToken>()) {
            return value.UncheckedGet<TfToken>().IsEmpty();
        }
        if (value.IsHolding<SdfPath>()) {
            return value.UncheckedGet<SdfPath>().IsEmpty();
        }

        return false;
    }

    // Natron authors a MoonRay enum by its choice name, which hdMoonray maps to the value; a number
    // is the value itself.
    bool
    readsFromVdbGeometry(const VtValue& source)
    {
        static const std::string kFromGeometry("from OpenVdbGeometry");
        if (source.IsHolding<TfToken>()) {
            return source.UncheckedGet<TfToken>().GetString() == kFromGeometry;
        }
        if (source.IsHolding<std::string>()) {
            return source.UncheckedGet<std::string>() == kFromGeometry;
        }

        return source.CanCast<int>() && (VtValue::Cast<int>(source).UncheckedGet<int>() == 1);
    }

    bool
    isBoundVolumeMap(const HdMaterialNodeSchema& node)
    {
        static const TfToken kOpenVdbMap("OpenVdbMap");
        static const TfToken kVdbSource("vdb_source");
        const HdTokenDataSourceHandle identifier = node.GetNodeIdentifier();
        if (!identifier || (identifier->GetTypedValue(0.f) != kOpenVdbMap)) {
            return false;
        }
        if (!readsFromVdbGeometry(parameterValue(node, kVdbSource))) {
            return false;
        }
        if (!isUnset(parameterValue(node, getVdbGeometryToken()))) {
            return false;
        }
        const HdMaterialConnectionVectorContainerSchema connections = node.GetInputConnections();

        return !connections || (connections.Get(getVdbGeometryToken()).GetNumElements() == 0);
    }

    bool
    hasBoundVolumeMap(const HdContainerDataSourceHandle& materialSource)
    {
        const HdMaterialSchema material = HdMaterialSchema::GetFromParent(materialSource);
        if (!material) {
            return false;
        }
        for (const TfToken& context : material.GetContainer()->GetNames()) {
            const HdMaterialNetworkSchema network(HdContainerDataSource::Cast(material.GetContainer()->Get(context)));
            const HdMaterialNodeContainerSchema nodes = network.GetNodes();
            if (!nodes) {
                continue;
            }
            for (const TfToken& name : nodes.GetNames()) {
                if (isBoundVolumeMap(nodes.Get(name))) {
                    return true;
                }
            }
        }

        return false;
    }

    // The parameters of material's bound-volume maps, which OpenVdbMap reads only when it loads.
    size_t
    boundVolumeMapsHash(const HdContainerDataSourceHandle& materialSource)
    {
        size_t hash = 0;
        const HdMaterialSchema material = HdMaterialSchema::GetFromParent(materialSource);
        if (!material) {
            return hash;
        }
        for (const TfToken& context : material.GetContainer()->GetNames()) {
            const HdMaterialNetworkSchema network(HdContainerDataSource::Cast(material.GetContainer()->Get(context)));
            const HdMaterialNodeContainerSchema nodes = network.GetNodes();
            if (!nodes) {
                continue;
            }
            for (const TfToken& name : nodes.GetNames()) {
                const HdMaterialNodeSchema node = nodes.Get(name);
                if (!isBoundVolumeMap(node) || !node.GetParameters()) {
                    continue;
                }
                hash = TfHash::Combine(hash, context.Hash(), name.Hash());
                for (const TfToken& parameter : node.GetParameters().GetNames()) {
                    hash = TfHash::Combine(hash, parameter.Hash(), parameterValue(node, parameter).GetHash());
                }
            }
        }

        return hash;
    }

    std::set<SdfPath>
    boundMaterials(const HdContainerDataSourceHandle& primSource)
    {
        std::set<SdfPath> materials;
        const HdMaterialBindingsSchema bindings = HdMaterialBindingsSchema::GetFromParent(primSource);
        if (!bindings) {
            return materials;
        }
        for (const TfToken& purpose : bindings.GetContainer()->GetNames()) {
            const HdPathDataSourceHandle material = bindings.GetMaterialBinding(purpose).GetPath();
            const SdfPath path = material ? material->GetTypedValue(0.f) : SdfPath();
            if (!path.IsEmpty()) {
                materials.insert(path);
            }
        }

        return materials;
    }

    // A node of the source material keeps its place under the copy, as hdMoonray names a shader by
    // its node's path and two materials' shaders of one name would be one shader.
    TfToken
    copiedNodeName(const TfToken& name,
                   const SdfPath& material,
                   const SdfPath& copy)
    {
        if (SdfPath::IsValidPathString(name.GetString())) {
            const SdfPath path(name.GetString());
            if (path.IsAbsolutePath() && path.HasPrefix(material)) {
                return path.ReplacePrefix(material, copy).GetToken();
            }
        }

        return copy.AppendChild(TfToken(TfMakeValidIdentifier(name.GetString()))).GetToken();
    }

    HdDataSourceBaseHandle
    copiedConnection(const HdMaterialConnectionSchema& connection,
                     const SdfPath& material,
                     const SdfPath& copy)
    {
        const HdTokenDataSourceHandle upstream = connection.GetUpstreamNodePath();
        if (!upstream) {
            return connection.GetContainer();
        }

        return HdContainerDataSourceEditor(connection.GetContainer())
            .Set(HdDataSourceLocator(HdMaterialConnectionSchemaTokens->upstreamNodePath),
                 HdRetainedTypedSampledDataSource<TfToken>::New(copiedNodeName(upstream->GetTypedValue(0.f), material, copy)))
            .Finish();
    }

    HdContainerDataSourceHandle
    copiedNetwork(const HdMaterialNetworkSchema& network,
                  const SdfPath& material,
                  const SdfPath& copy,
                  const SdfPath& volume,
                  const std::string& loadKey)
    {
        HdContainerDataSourceEditor editor(network.GetContainer());
        const HdMaterialNodeContainerSchema nodes = network.GetNodes();
        if (nodes) {
            TfTokenVector names;
            std::vector<HdDataSourceBaseHandle> copied;
            for (const TfToken& name : nodes.GetNames()) {
                const HdMaterialNodeSchema node = nodes.Get(name);
                if (!node) {
                    continue;
                }
                HdContainerDataSourceEditor nodeEditor(node.GetContainer());
                const HdMaterialConnectionVectorContainerSchema inputs = node.GetInputConnections();
                if (inputs) {
                    TfTokenVector inputNames;
                    std::vector<HdDataSourceBaseHandle> inputConnections;
                    for (const TfToken& input : inputs.GetNames()) {
                        const HdMaterialConnectionVectorSchema connections = inputs.Get(input);
                        std::vector<HdDataSourceBaseHandle> elements;
                        for (size_t i = 0; i < connections.GetNumElements(); ++i) {
                            elements.push_back(copiedConnection(connections.GetElement(i), material, copy));
                        }
                        inputNames.push_back(input);
                        inputConnections.push_back(HdMaterialConnectionVectorSchema::BuildRetained(elements.size(), elements.data()));
                    }
                    nodeEditor.Set(HdDataSourceLocator(HdMaterialNodeSchemaTokens->inputConnections),
                                   HdMaterialConnectionVectorContainerSchema::BuildRetained(inputNames.size(), inputNames.data(), inputConnections.data()));
                }
                if (isBoundVolumeMap(node)) {
                    // A string, not an SdfPath: hdMoonray takes a string or token parameter that is
                    // an absolute prim path for the rprim of that path.
                    nodeEditor.Set(HdDataSourceLocator(HdMaterialNodeSchemaTokens->parameters, getVdbGeometryToken()), parameter(VtValue(volume.GetString())));
                    // Unread when the map samples a geometry, but a change of it reloads the map.
                    nodeEditor.Set(HdDataSourceLocator(HdMaterialNodeSchemaTokens->parameters, getTextureToken()), parameter(VtValue(loadKey)));
                }
                names.push_back(copiedNodeName(name, material, copy));
                copied.push_back(nodeEditor.Finish());
            }
            editor.Set(HdDataSourceLocator(HdMaterialNetworkSchemaTokens->nodes), HdMaterialNodeContainerSchema::BuildRetained(names.size(), names.data(), copied.data()));
        }
        const HdMaterialConnectionContainerSchema terminals = network.GetTerminals();
        if (terminals) {
            TfTokenVector names;
            std::vector<HdDataSourceBaseHandle> copied;
            for (const TfToken& name : terminals.GetNames()) {
                const HdMaterialConnectionSchema terminal = terminals.Get(name);
                if (terminal) {
                    names.push_back(name);
                    copied.push_back(copiedConnection(terminal, material, copy));
                }
            }
            editor.Set(HdDataSourceLocator(HdMaterialNetworkSchemaTokens->terminals), HdMaterialConnectionContainerSchema::BuildRetained(names.size(), names.data(), copied.data()));
        }
        // The material interface stays as is: its mappings name nodes relative to the
        // material prim, so they still resolve under the copy path.
        return editor.Finish();
    } // copiedNetwork

    HdContainerDataSourceHandle
    copiedMaterial(const HdContainerDataSourceHandle& materialSource,
                   const SdfPath& material,
                   const SdfPath& copy,
                   const SdfPath& volume,
                   const std::string& loadKey)
    {
        const HdMaterialSchema schema = HdMaterialSchema::GetFromParent(materialSource);
        if (!schema) {
            return materialSource;
        }
        HdContainerDataSourceEditor editor(materialSource);
        for (const TfToken& context : schema.GetContainer()->GetNames()) {
            const HdMaterialNetworkSchema network(HdContainerDataSource::Cast(schema.GetContainer()->Get(context)));
            if (network) {
                editor.Set(HdMaterialSchema::GetDefaultLocator().Append(context), copiedNetwork(network, material, copy, volume, loadKey));
            }
        }

        return editor.Finish();
    }

    class FieldsFilter;
    typedef TfRefPtr<FieldsFilter> FieldsFilterRefPtr;

    class FieldsFilter
        : public HdSingleInputFilteringSceneIndexBase {
    public:
        static FieldsFilterRefPtr New(const HdSceneIndexBaseRefPtr& input)
        {
            return TfCreateRefPtr(new FieldsFilter(input));
        }

        HdSceneIndexPrim GetPrim(const SdfPath& path) const override
        {
            if (path == getEmissionMaterialPath()) {
                return { HdPrimTypeTokens->material, _emissionMaterial };
            }
            if (path == getScopePath()) {
                return { TfToken(), HdRetainedContainerDataSource::New() };
            }
            if (isBoundVolumeMaterialPath(path)) {
                HdSceneIndexPrim copy = getCopy(path);
                if (copy.dataSource) {
                    return copy;
                }
            }
            HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
            if ((prim.primType != HdPrimTypeTokens->volume) || !prim.dataSource) {
                return prim;
            }
            static const TfToken kDensity("density");
            static const TfToken kEmission("emission");
            std::vector<DelegateSupport::FieldGrid> fields;
            std::map<TfToken, SdfPath> fieldPaths;
            const HdVolumeFieldBindingSchema fieldBindings = HdVolumeFieldBindingSchema::GetFromParent(prim.dataSource);
            for (const TfToken& name : fieldBindings.GetVolumeFieldBindingNames()) {
                const HdPathDataSourceHandle target = fieldBindings.GetVolumeFieldBinding(name);
                const SdfPath fieldPath = target ? target->GetTypedValue(0.f) : SdfPath();
                if (fieldPath.IsEmpty()) {
                    continue;
                }
                DelegateSupport::FieldGrid field;
                field.name = name;
                readGrid(HdVolumeFieldSchema::GetFromParent(_GetInputSceneIndex()->GetPrim(fieldPath).dataSource), &field);
                fields.push_back(field);
                fieldPaths[name] = fieldPath;
            }
            noteVolume(path, fieldPaths);
            const DelegateSupport::FieldPlan plan = DelegateSupport::planFields(fields, DelegateSupport::VolumeLimits::moonRay());
            for (const TfToken& name : plan.leftOut) {
                fieldPaths.erase(name);
            }
            if (!plan.density.IsEmpty()) {
                fieldPaths[kDensity] = fieldPaths[plan.density];
            }
            const bool bindEmission = fieldPaths.count(kEmission) && !hasBinding(prim.dataSource);
            const std::map<SdfPath, SdfPath> copies = copiesFor(path, prim.dataSource);
            if (plan.leftOut.empty() && plan.density.IsEmpty() && !bindEmission && copies.empty()) {
                return prim;
            }
            HdContainerDataSourceEditor editor(prim.dataSource);
            if (!plan.leftOut.empty() || !plan.density.IsEmpty()) {
                TfTokenVector names;
                std::vector<HdDataSourceBaseHandle> targets;
                for (const std::pair<const TfToken, SdfPath>& field : fieldPaths) {
                    names.push_back(field.first);
                    targets.push_back(HdRetainedTypedSampledDataSource<SdfPath>::New(field.second));
                }
                editor.Set(HdVolumeFieldBindingSchema::GetDefaultLocator(), HdVolumeFieldBindingSchema::BuildRetained(names.size(), names.data(), targets.data()));
            }
            if (bindEmission) {
                editor.Set(HdMaterialBindingsSchema::GetDefaultLocator(), buildEmissionBindings());
            }
            if (!copies.empty()) {
                const HdMaterialBindingsSchema bindings = HdMaterialBindingsSchema::GetFromParent(prim.dataSource);
                for (const TfToken& purpose : bindings.GetContainer()->GetNames()) {
                    const HdPathDataSourceHandle material = bindings.GetMaterialBinding(purpose).GetPath();
                    const std::map<SdfPath, SdfPath>::const_iterator copy = material ? copies.find(material->GetTypedValue(0.f)) : copies.end();
                    if (copy != copies.end()) {
                        editor.Set(HdMaterialBindingsSchema::GetDefaultLocator().Append(purpose).Append(HdMaterialBindingSchemaTokens->path),
                                   HdRetainedTypedSampledDataSource<SdfPath>::New(copy->second));
                    }
                }
            }
            prim.dataSource = editor.Finish();

            return prim;
        }

        SdfPathVector GetChildPrimPaths(const SdfPath& path) const override
        {
            if (path == getEmissionMaterialPath()) {
                return SdfPathVector();
            }
            if (path == getScopePath()) {
                return SdfPathVector { getEmissionMaterialPath() };
            }
            SdfPathVector children = _GetInputSceneIndex()->GetChildPrimPaths(path);
            if (path.IsAbsoluteRootPath() && (std::find(children.begin(), children.end(), getScopePath()) == children.end())) {
                children.push_back(getScopePath());
            }
            const HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
            if ((prim.primType == HdPrimTypeTokens->volume) && prim.dataSource) {
                for (const std::pair<const SdfPath, SdfPath>& copy : copiesFor(path, prim.dataSource)) {
                    children.push_back(copy.second);
                }
            }

            return children;
        }

    protected:
        void _PrimsAdded(const HdSceneIndexBase& /*sender*/,
                         const HdSceneIndexObserver::AddedPrimEntries& entries) override
        {
            HdSceneIndexObserver::DirtiedPrimEntries dirtied;
            std::set<SdfPath> addedVolumes;
            std::set<SdfPath> changed;
            bool announce = false;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                for (const HdSceneIndexObserver::AddedPrimEntry& entry : entries) {
                    if (entry.primType == HdPrimTypeTokens->volume) {
                        if (!_announced) {
                            _announced = true;
                            announce = true;
                        }
                        addedVolumes.insert(entry.primPath);
                    } else if (_volumeMaterials.count(entry.primPath)) {
                        changed.insert(entry.primPath);
                    }
                    dirtyUsersOf(entry.primPath, &dirtied);
                    usersOfMaterial(entry.primPath, &changed);
                    volumesWithCopiesUsing(entry.primPath, &changed);
                }
            }
            if (announce) {
                HdSceneIndexObserver::AddedPrimEntries added(entries);
                added.emplace_back(getScopePath(), TfToken());
                added.emplace_back(getEmissionMaterialPath(), HdPrimTypeTokens->material);
                _SendPrimsAdded(added);
            } else {
                _SendPrimsAdded(entries);
            }
            Changes changes;
            for (const SdfPath& volume : addedVolumes) {
                restudy(volume, true, true, &changes);
            }
            for (const SdfPath& volume : changed) {
                if (!addedVolumes.count(volume)) {
                    restudy(volume, false, true, &changes);
                }
            }
            dirtied.insert(dirtied.end(), changes.dirtied.begin(), changes.dirtied.end());
            send(changes);
            if (!dirtied.empty()) {
                _SendPrimsDirtied(dirtied);
            }
        }

        void _PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                           const HdSceneIndexObserver::RemovedPrimEntries& entries) override
        {
            _SendPrimsRemoved(entries);
            HdSceneIndexObserver::DirtiedPrimEntries dirtied;
            std::set<SdfPath> changed;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                for (const HdSceneIndexObserver::RemovedPrimEntry& entry : entries) {
                    if (getScopePath().HasPrefix(entry.primPath)) {
                        _announced = false;
                    }
                    for (std::map<SdfPath, std::set<SdfPath>>::iterator it = _volumeFields.lower_bound(entry.primPath); (it != _volumeFields.end()) && it->first.HasPrefix(entry.primPath);) {
                        for (const SdfPath& field : it->second) {
                            forgetUser(field, it->first);
                        }
                        it = _volumeFields.erase(it);
                    }
                    // The copies are below their volume, so they went with it.
                    for (std::map<SdfPath, std::set<SdfPath>>::iterator it = _volumeMaterials.lower_bound(entry.primPath); (it != _volumeMaterials.end()) && it->first.HasPrefix(entry.primPath);) {
                        for (const SdfPath& material : it->second) {
                            forgetMaterialUser(material, it->first);
                        }
                        _volumeCopies.erase(it->first);
                        it = _volumeMaterials.erase(it);
                    }
                }
                for (const HdSceneIndexObserver::RemovedPrimEntry& entry : entries) {
                    for (std::map<SdfPath, std::set<SdfPath>>::const_iterator it = _fieldUsers.lower_bound(entry.primPath); (it != _fieldUsers.end()) && it->first.HasPrefix(entry.primPath); ++it) {
                        dirtyUsersOf(it->first, &dirtied);
                    }
                    for (std::map<SdfPath, std::set<SdfPath>>::const_iterator it = _materialUsers.lower_bound(entry.primPath); (it != _materialUsers.end()) && it->first.HasPrefix(entry.primPath); ++it) {
                        changed.insert(it->second.begin(), it->second.end());
                    }
                }
            }
            Changes changes;
            for (const SdfPath& volume : changed) {
                restudy(volume, false, false, &changes);
            }
            dirtied.insert(dirtied.end(), changes.dirtied.begin(), changes.dirtied.end());
            send(changes);
            if (!dirtied.empty()) {
                _SendPrimsDirtied(dirtied);
            }
        }

        void _PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                           const HdSceneIndexObserver::DirtiedPrimEntries& entries) override
        {
            // Which fields are kept depends on the field bindings and the emission binding on both
            // them and the material bindings, so a dirty of either dirties both.
            static const HdDataSourceLocatorSet kBindings = { HdMaterialBindingsSchema::GetDefaultLocator(), HdVolumeFieldBindingSchema::GetDefaultLocator() };
            bool widened = false;
            for (const HdSceneIndexObserver::DirtiedPrimEntry& entry : entries) {
                if (entry.dirtyLocators.Intersects(kBindings)) {
                    widened = true;
                    break;
                }
            }
            if (widened) {
                HdSceneIndexObserver::DirtiedPrimEntries forwarded(entries);
                for (HdSceneIndexObserver::DirtiedPrimEntry& entry : forwarded) {
                    if (entry.dirtyLocators.Intersects(kBindings)) {
                        entry.dirtyLocators.insert(kBindings);
                    }
                }
                _SendPrimsDirtied(forwarded);
            } else {
                _SendPrimsDirtied(entries);
            }
            HdSceneIndexObserver::DirtiedPrimEntries dirtied;
            std::set<SdfPath> rebound;
            std::set<SdfPath> changed;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                for (const HdSceneIndexObserver::DirtiedPrimEntry& entry : entries) {
                    if (entry.dirtyLocators.Intersects(HdVolumeFieldSchema::GetDefaultLocator())) {
                        dirtyUsersOf(entry.primPath, &dirtied);
                        volumesWithCopiesUsing(entry.primPath, &changed);
                    }
                    if (entry.dirtyLocators.Intersects(HdXformSchema::GetDefaultLocator()) && _volumeCopies.count(entry.primPath)) {
                        changed.insert(entry.primPath);
                    }
                    if (entry.dirtyLocators.Intersects(kBindings) && _volumeMaterials.count(entry.primPath)) {
                        // Another field is another grid for the copies' maps to sample.
                        (entry.dirtyLocators.Intersects(HdVolumeFieldBindingSchema::GetDefaultLocator()) ? changed : rebound).insert(entry.primPath);
                    }
                    if (entry.dirtyLocators.Intersects(HdMaterialSchema::GetDefaultLocator())) {
                        usersOfMaterial(entry.primPath, &changed);
                    }
                }
            }
            Changes changes;
            for (const SdfPath& volume : changed) {
                restudy(volume, false, true, &changes);
            }
            for (const SdfPath& volume : rebound) {
                if (!changed.count(volume)) {
                    restudy(volume, false, false, &changes);
                }
            }
            dirtied.insert(dirtied.end(), changes.dirtied.begin(), changes.dirtied.end());
            send(changes);
            if (!dirtied.empty()) {
                _SendPrimsDirtied(dirtied);
            }
        }

    private:
        explicit FieldsFilter(const HdSceneIndexBaseRefPtr& input)
            : HdSingleInputFilteringSceneIndexBase(input)
            , _emissionMaterial(buildEmissionMaterial())
        {
            SetDisplayName("Natron: volume fields MoonRay can render");
        }

        struct Changes {
            HdSceneIndexObserver::AddedPrimEntries added;
            HdSceneIndexObserver::RemovedPrimEntries removed;
            HdSceneIndexObserver::DirtiedPrimEntries dirtied;
        };

        void send(const Changes& changes)
        {
            if (!changes.removed.empty()) {
                _SendPrimsRemoved(changes.removed);
            }
            if (!changes.added.empty()) {
                _SendPrimsAdded(changes.added);
            }
        }

        // By material, the copy of it the volume is bound to instead.
        std::map<SdfPath, SdfPath> copiesFor(const SdfPath& volume,
                                             const HdContainerDataSourceHandle& volumeSource) const
        {
            std::map<SdfPath, SdfPath> copies;
            const std::set<SdfPath> materials = boundMaterials(volumeSource);
            noteMaterials(volume, materials);
            for (const SdfPath& material : materials) {
                const HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(material);
                if ((prim.primType == HdPrimTypeTokens->material) && hasBoundVolumeMap(prim.dataSource)) {
                    copies[material] = getBoundVolumeMaterialPath(material, volume);
                }
            }

            return copies;
        }

        /*
         * The files and grids of the volume's fields and its transform, which OpenVdbMap reads only
         * when it loads, so they go into the key its texture is set to.
         */
        size_t volumeHash(const HdContainerDataSourceHandle& volumeSource) const
        {
            size_t hash = 0;
            const HdVolumeFieldBindingSchema fieldBindings = HdVolumeFieldBindingSchema::GetFromParent(volumeSource);
            for (const TfToken& name : fieldBindings.GetVolumeFieldBindingNames()) {
                const HdPathDataSourceHandle target = fieldBindings.GetVolumeFieldBinding(name);
                const SdfPath fieldPath = target ? target->GetTypedValue(0.f) : SdfPath();
                hash = TfHash::Combine(hash, name.Hash(), fieldPath.GetHash());
                if (fieldPath.IsEmpty()) {
                    continue;
                }
                const HdVolumeFieldSchema field = HdVolumeFieldSchema::GetFromParent(_GetInputSceneIndex()->GetPrim(fieldPath).dataSource);
                const HdAssetPathDataSourceHandle file = field.GetFilePath();
                const HdTokenDataSourceHandle grid = field.GetFieldName();
                const HdIntDataSourceHandle index = field.GetFieldIndex();
                const SdfAssetPath asset = file ? file->GetTypedValue(0.f) : SdfAssetPath();
                hash = TfHash::Combine(hash, std::hash<std::string>()(asset.GetAssetPath()), std::hash<std::string>()(asset.GetResolvedPath()), grid ? grid->GetTypedValue(0.f).Hash() : size_t(0), index ? index->GetTypedValue(0.f) : -1);
            }
            const HdMatrixDataSourceHandle matrix = HdXformSchema::GetFromParent(volumeSource).GetMatrix();
            if (matrix) {
                const GfMatrix4d xform = matrix->GetTypedValue(0.f);
                const double* values = xform.GetArray();
                for (int i = 0; i < 16; ++i) {
                    hash = TfHash::Combine(hash, std::hash<double>()(values[i]));
                }
            }

            return hash;
        }

        HdSceneIndexPrim getCopy(const SdfPath& path) const
        {
            const SdfPath volume = path.GetParentPath();
            const HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(volume);
            if ((prim.primType != HdPrimTypeTokens->volume) || !prim.dataSource) {
                return HdSceneIndexPrim();
            }
            for (const std::pair<const SdfPath, SdfPath>& copy : copiesFor(volume, prim.dataSource)) {
                if (copy.second == path) {
                    const HdContainerDataSourceHandle materialSource = _GetInputSceneIndex()->GetPrim(copy.first).dataSource;
                    const size_t state = TfHash::Combine(volumeHash(prim.dataSource), boundVolumeMapsHash(materialSource));

                    return { HdPrimTypeTokens->material, copiedMaterial(materialSource, copy.first, path, volume, getLoadKey(state)) };
                }
            }

            return HdSceneIndexPrim();
        }

        /*
         * Brings what was announced of volume's copies up to date. A copy is announced again when
         * the volume itself was added, as a volume added anew has none in the render index;
         * refresh dirties the copies that are kept, for a change of their source material that
         * leaves their maps alone, and for a change of what the maps load, which reloads them
         * through the key their texture is set to. The volume's bindings are dirtied whenever its
         * set of copies differs.
         */
        void restudy(const SdfPath& volume,
                     bool volumeAdded,
                     bool refresh,
                     Changes* changes) const
        {
            const HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(volume);
            std::map<SdfPath, SdfPath> copies;
            if ((prim.primType == HdPrimTypeTokens->volume) && prim.dataSource) {
                copies = copiesFor(volume, prim.dataSource);
                std::map<TfToken, SdfPath> fieldPaths;
                const HdVolumeFieldBindingSchema fieldBindings = HdVolumeFieldBindingSchema::GetFromParent(prim.dataSource);
                for (const TfToken& name : fieldBindings.GetVolumeFieldBindingNames()) {
                    const HdPathDataSourceHandle target = fieldBindings.GetVolumeFieldBinding(name);
                    if (target && !target->GetTypedValue(0.f).IsEmpty()) {
                        fieldPaths[name] = target->GetTypedValue(0.f);
                    }
                }
                noteVolume(volume, fieldPaths);
            }
            std::lock_guard<std::mutex> lock(_mutex);
            if (prim.primType != HdPrimTypeTokens->volume) {
                std::map<SdfPath, std::set<SdfPath>>::iterator materials = _volumeMaterials.find(volume);
                if (materials != _volumeMaterials.end()) {
                    for (const SdfPath& material : materials->second) {
                        forgetMaterialUser(material, volume);
                    }
                    _volumeMaterials.erase(materials);
                }
            }
            std::map<SdfPath, SdfPath>& previous = _volumeCopies[volume];
            for (const std::pair<const SdfPath, SdfPath>& copy : previous) {
                const std::map<SdfPath, SdfPath>::const_iterator kept = copies.find(copy.first);
                if ((kept == copies.end()) || (kept->second != copy.second)) {
                    changes->removed.emplace_back(copy.second);
                }
            }
            for (const std::pair<const SdfPath, SdfPath>& copy : copies) {
                const std::map<SdfPath, SdfPath>::const_iterator old = previous.find(copy.first);
                const bool known = (old != previous.end()) && (old->second == copy.second);
                if (volumeAdded || !known) {
                    changes->added.emplace_back(copy.second, HdPrimTypeTokens->material);
                } else if (refresh) {
                    changes->dirtied.emplace_back(copy.second, HdMaterialSchema::GetDefaultLocator());
                }
            }
            if ((previous != copies) && !volumeAdded) {
                changes->dirtied.emplace_back(volume, HdMaterialBindingsSchema::GetDefaultLocator());
            }
            if (copies.empty()) {
                _volumeCopies.erase(volume);
            } else {
                previous = copies;
            }
        } // restudy

        // Notes the materials bound to a volume, a change of which may change its copies.
        void noteMaterials(const SdfPath& volume,
                           const std::set<SdfPath>& materials) const
        {
            std::lock_guard<std::mutex> lock(_mutex);
            std::map<SdfPath, std::set<SdfPath>>::iterator previous = _volumeMaterials.find(volume);
            if (previous != _volumeMaterials.end()) {
                if (previous->second == materials) {
                    return;
                }
                for (const SdfPath& material : previous->second) {
                    forgetMaterialUser(material, volume);
                }
            }
            for (const SdfPath& material : materials) {
                _materialUsers[material].insert(volume);
            }
            _volumeMaterials[volume] = materials;
        }

        // Needs _mutex.
        void forgetMaterialUser(const SdfPath& material,
                                const SdfPath& volume) const
        {
            std::map<SdfPath, std::set<SdfPath>>::iterator users = _materialUsers.find(material);
            if (users == _materialUsers.end()) {
                return;
            }
            users->second.erase(volume);
            if (users->second.empty()) {
                _materialUsers.erase(users);
            }
        }

        // Needs _mutex.
        void usersOfMaterial(const SdfPath& material,
                             std::set<SdfPath>* volumes) const
        {
            std::map<SdfPath, std::set<SdfPath>>::const_iterator users = _materialUsers.find(material);
            if (users != _materialUsers.end()) {
                volumes->insert(users->second.begin(), users->second.end());
            }
        }

        // Needs _mutex. The volumes with copies that read field, whose copies' paths it is part of.
        void volumesWithCopiesUsing(const SdfPath& field,
                                    std::set<SdfPath>* volumes) const
        {
            std::map<SdfPath, std::set<SdfPath>>::const_iterator users = _fieldUsers.find(field);
            if (users == _fieldUsers.end()) {
                return;
            }
            for (const SdfPath& volume : users->second) {
                if (_volumeCopies.count(volume)) {
                    volumes->insert(volume);
                }
            }
        }

        // Notes a volume's fields, a change of whose grid may change what is kept of the volume.
        void noteVolume(const SdfPath& volume,
                        const std::map<TfToken, SdfPath>& fieldPaths) const
        {
            std::set<SdfPath> fields;
            for (const std::pair<const TfToken, SdfPath>& field : fieldPaths) {
                fields.insert(field.second);
            }
            std::lock_guard<std::mutex> lock(_mutex);
            std::map<SdfPath, std::set<SdfPath>>::iterator previous = _volumeFields.find(volume);
            if (previous != _volumeFields.end()) {
                if (previous->second == fields) {
                    return;
                }
                for (const SdfPath& field : previous->second) {
                    forgetUser(field, volume);
                }
            }
            for (const SdfPath& field : fields) {
                _fieldUsers[field].insert(volume);
            }
            _volumeFields[volume] = fields;
        }

        // Needs _mutex.
        void forgetUser(const SdfPath& field,
                        const SdfPath& volume) const
        {
            std::map<SdfPath, std::set<SdfPath>>::iterator users = _fieldUsers.find(field);
            if (users == _fieldUsers.end()) {
                return;
            }
            users->second.erase(volume);
            if (users->second.empty()) {
                _fieldUsers.erase(users);
            }
        }

        // Needs _mutex.
        void dirtyUsersOf(const SdfPath& field,
                          HdSceneIndexObserver::DirtiedPrimEntries* dirtied) const
        {
            std::map<SdfPath, std::set<SdfPath>>::const_iterator users = _fieldUsers.find(field);
            if (users == _fieldUsers.end()) {
                return;
            }
            for (const SdfPath& volume : users->second) {
                dirtied->emplace_back(volume, HdDataSourceLocatorSet { HdMaterialBindingsSchema::GetDefaultLocator(), HdVolumeFieldBindingSchema::GetDefaultLocator() });
            }
        }

        const HdContainerDataSourceHandle _emissionMaterial;
        mutable std::mutex _mutex;
        bool _announced = false;
        // Ordered, so that everything below a removed prim is one range.
        mutable std::map<SdfPath, std::set<SdfPath>> _volumeFields;
        mutable std::map<SdfPath, std::set<SdfPath>> _fieldUsers;
        mutable std::map<SdfPath, std::set<SdfPath>> _volumeMaterials;
        mutable std::map<SdfPath, std::set<SdfPath>> _materialUsers;
        // By volume, the copies announced for it, by source material.
        mutable std::map<SdfPath, std::map<SdfPath, SdfPath>> _volumeCopies;
    };
} // anonymous namespace

const SdfPath&
getEmissionMaterialPath()
{
    static const SdfPath path = getScopePath().AppendChild(TfToken("volumeEmission"));

    return path;
}

SdfPath
getBoundVolumeMaterialPath(const SdfPath& material,
                           const SdfPath& volume)
{
    const size_t hash = std::hash<std::string>()(material.GetString() + '\n' + volume.GetString());

    return volume.AppendChild(TfToken(getCopyPrefix() + TfStringPrintf("%016zx", hash)));
}

bool
isBoundVolumeMaterialPath(const SdfPath& path)
{
    return path.IsPrimPath() && TfStringStartsWith(path.GetName(), getCopyPrefix());
}

void
registerForMoonRay()
{
    static std::once_flag once;
    std::call_once(once, []() {
        HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
            kMoonRayDisplayName,
            [](const std::string& /*renderInstanceId*/, const HdSceneIndexBaseRefPtr& input, const HdContainerDataSourceHandle& /*args*/) -> HdSceneIndexBaseRefPtr {
                return New(input);
            },
            HdContainerDataSourceHandle(),
            0,
            HdSceneIndexPluginRegistry::InsertionOrderAtStart);
    });
}

HdSceneIndexBaseRefPtr
New(const HdSceneIndexBaseRefPtr& input)
{
    return FieldsFilter::New(input);
}
} // namespace MoonRayVolumeFields

NATRON_NAMESPACE_EXIT
