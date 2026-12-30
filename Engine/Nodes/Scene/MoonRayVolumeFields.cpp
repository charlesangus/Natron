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
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#include <sys/stat.h>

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

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/USDVolumeMaterial.h"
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

    const TfToken&
    getDensityToken()
    {
        static const TfToken token("density");

        return token;
    }

    const TfToken&
    getEmissionToken()
    {
        static const TfToken token("emission");

        return token;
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

    // The material bound for all purposes, or else for the first purpose that binds one; empty when
    // none is bound.
    SdfPath
    boundMaterial(const HdContainerDataSourceHandle& primSource)
    {
        const HdMaterialBindingsSchema bindings = HdMaterialBindingsSchema::GetFromParent(primSource);
        if (!bindings) {
            return SdfPath();
        }
        const HdPathDataSourceHandle all = bindings.GetMaterialBinding().GetPath();
        if (all && !all->GetTypedValue(0.f).IsEmpty()) {
            return all->GetTypedValue(0.f);
        }
        for (const TfToken& purpose : bindings.GetContainer()->GetNames()) {
            const HdPathDataSourceHandle material = bindings.GetMaterialBinding(purpose).GetPath();
            if (material && !material->GetTypedValue(0.f).IsEmpty()) {
                return material->GetTypedValue(0.f);
            }
        }

        return SdfPath();
    }

    // A volume bound to a material without a volume terminal is treated as unbound, so it takes the
    // emission material when it has an emission field. A MaterialX volume terminal counts even
    // before translation: MtlxSceneIndex may come after this filter, and a volume material that
    // fails to translate still falls back with a volume terminal.
    bool
    lacksVolumeShader(const HdSceneIndexPrim& material)
    {
        if (material.primType != HdPrimTypeTokens->material) {
            return false;
        }
        static const TfTokenVector contexts = { TfToken("moonray"), TfToken("mtlx") };
        const HdMaterialNetworkSchema network = HdMaterialSchema::GetFromParent(material.dataSource).GetMaterialNetwork(contexts);

        return !network.GetTerminals().Get(HdMaterialSchemaTokens->volume).IsDefined();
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

    const TfToken&
    getOpenVdbAssetType()
    {
        static const TfToken type("openvdbAsset");

        return type;
    }

    // The children of a volume that bind its fields from the file holding the ones grid.
    const TfToken&
    getOnesFieldPrimName()
    {
        static const TfToken name(kGeoVDBOnesGridName);

        return name;
    }

    const std::string&
    getCombinedFieldPrefix()
    {
        static const std::string prefix("__natronMoonRayField_");

        return prefix;
    }

    // The node at the far end of the first connection of input on node, empty for none.
    TfToken
    upstreamOf(const HdMaterialNodeSchema& node,
               const TfToken& input)
    {
        const HdMaterialConnectionVectorContainerSchema inputs = node.GetInputConnections();
        if (!inputs) {
            return TfToken();
        }
        const HdMaterialConnectionVectorSchema connections = inputs.Get(input);
        if (connections.GetNumElements() == 0) {
            return TfToken();
        }
        const HdTokenDataSourceHandle upstream = connections.GetElement(0).GetUpstreamNodePath();

        return upstream ? upstream->GetTypedValue(0.f) : TfToken();
    }

    TfToken
    nodeIdentifier(const HdMaterialNodeSchema& node)
    {
        const HdTokenDataSourceHandle identifier = node.GetNodeIdentifier();

        return identifier ? identifier->GetTypedValue(0.f) : TfToken();
    }

    /*
     * Whether materialSource is a USDVolumeMaterial whose MoonRay network colours its emission
     * from the volume's grids through maps: its BaseVolume's emission colour comes from the
     * RampMap that material names kUSDVolumeMaterialMoonRayBlackbody or the OpMap it names
     * kUSDVolumeMaterialMoonRayEmission, and so only multiplies an emission grid.
     */
    bool
    isMoonRayMapEmission(const HdContainerDataSourceHandle& materialSource)
    {
        static const TfToken kContext("moonray");
        static const TfToken kEmissionColor("emission_color");
        static const TfToken kBaseVolume("BaseVolume");
        static const TfToken kRampMap("RampMap");
        static const TfToken kOpMap("OpMap");
        static const std::string kBlackbodyNode(kUSDVolumeMaterialMoonRayBlackbody);
        static const std::string kEmissionNode(kUSDVolumeMaterialMoonRayEmission);
        const HdMaterialSchema material = HdMaterialSchema::GetFromParent(materialSource);
        if (!material) {
            return false;
        }
        const HdMaterialNetworkSchema network(HdContainerDataSource::Cast(material.GetContainer()->Get(kContext)));
        const HdMaterialNodeContainerSchema nodes = network.GetNodes();
        const HdMaterialConnectionContainerSchema terminals = network.GetTerminals();
        if (!nodes || !terminals) {
            return false;
        }
        const HdTokenDataSourceHandle terminal = terminals.Get(HdMaterialSchemaTokens->volume).GetUpstreamNodePath();
        if (!terminal) {
            return false;
        }
        const HdMaterialNodeSchema volume = nodes.Get(terminal->GetTypedValue(0.f));
        if (!volume || (nodeIdentifier(volume) != kBaseVolume)) {
            return false;
        }
        const TfToken source = upstreamOf(volume, kEmissionColor);
        if (source.IsEmpty()) {
            return false;
        }
        const TfToken identifier = nodeIdentifier(nodes.Get(source));
        const std::string& name = source.GetString();
        const auto named = [&name](const std::string& node) { return (name == node) || TfStringEndsWith(name, "/" + node); };

        return ((identifier == kRampMap) && named(kBlackbodyNode)) || ((identifier == kOpMap) && named(kEmissionNode));
    }

    // What a field prim reads: its file, resolved, and the grid in it.
    struct FieldSource {
        std::string file;
        TfToken fieldName;
        int fieldIndex = -1;
    };

    // False when the field names no file or no grid, or its file cannot be read or holds no such grid.
    bool
    readSource(const HdContainerDataSourceHandle& fieldSource,
               FieldSource* source)
    {
        const HdVolumeFieldSchema schema = HdVolumeFieldSchema::GetFromParent(fieldSource);
        const HdAssetPathDataSourceHandle filePath = schema.GetFilePath();
        const HdTokenDataSourceHandle fieldName = schema.GetFieldName();
        if (!filePath || !fieldName) {
            return false;
        }
        const SdfAssetPath asset = filePath->GetTypedValue(0.f);
        source->file = asset.GetResolvedPath().empty() ? asset.GetAssetPath() : asset.GetResolvedPath();
        source->fieldName = fieldName->GetTypedValue(0.f);
        const HdIntDataSourceHandle fieldIndex = schema.GetFieldIndex();
        source->fieldIndex = fieldIndex ? fieldIndex->GetTypedValue(0.f) : -1;
        if (source->file.empty() || source->fieldName.IsEmpty()) {
            return false;
        }
        std::vector<VolumeFields::Grid> grids;
        std::string error;
        if (!VolumeFields::readGridsCached(source->file, &grids, &error)) {
            return false;
        }

        return !VolumeFields::boundGrids(grids, source->fieldName.GetString(), source->fieldIndex).empty();
    }

    bool
    holdsOnesGrid(const std::string& file)
    {
        std::vector<VolumeFields::Grid> grids;
        std::string error;
        if (!VolumeFields::readGridsCached(file, &grids, &error)) {
            return false;
        }

        return std::any_of(grids.begin(), grids.end(), [](const VolumeFields::Grid& grid) { return grid.name == kGeoVDBOnesGridName; });
    }

    // A grid of a volume's combined file and the name it is stored under there.
    struct CombinedGrid {
        FieldSource source;
        std::string storedName;
    };

    // Which version of the file is on disk, so an edited file makes a new combined one.
    std::string
    fileVersion(const std::string& path)
    {
        struct stat info;
        if (::stat(path.c_str(), &info) != 0) {
            return std::string();
        }

        return TfStringPrintf("%lld:%lld.%09ld:%llu", (long long)info.st_size, (long long)info.st_mtim.tv_sec, (long)info.st_mtim.tv_nsec, (unsigned long long)info.st_ino);
    }

    struct CombinedFile {
        std::mutex mutex;
        std::string path;
        // Set once the file could not be made, other than by a cancel: it is not tried again
        // until a source file changes on disk, which makes another entry.
        bool failed = false;
        std::string error;
    };

    // Past this many entries the map starts over, as VolumeFields::readGridsCached() does.
    const std::size_t kMaxCombinedFiles = 4096;

    // One entry per set of grids, so that renders of one volume and frame write its file once.
    std::shared_ptr<CombinedFile>
    combinedFileOf(const std::vector<CombinedGrid>& grids)
    {
        std::string key;
        for (const CombinedGrid& grid : grids) {
            key += grid.storedName + '\n' + grid.source.file + '\n' + fileVersion(grid.source.file) + '\n' + grid.source.fieldName.GetString() + '\n' + std::to_string(grid.source.fieldIndex) + '\n';
        }
        static std::mutex mutex;
        static std::map<std::string, std::shared_ptr<CombinedFile>> files;
        std::lock_guard<std::mutex> lock(mutex);
        if ((files.size() >= kMaxCombinedFiles) && !files.count(key)) {
            files.clear();
        }
        std::shared_ptr<CombinedFile>& file = files[key];
        if (!file) {
            file = std::make_shared<CombinedFile>();
        }

        return file;
    }

    /*
     * The file of grids followed by their ones grid, in the VDB cache directory: hdMoonray reads
     * every field of a volume from one file, so a volume read from files of its own gets one
     * holding both. Written on the thread that syncs the field, and given up, leaving no file and
     * cancelled set, once the render that thread runs is cancelled; the render then drops its
     * engine, so the next one asks again. Any other failure is kept in the entry with its error,
     * and the file is not tried again.
     */
    bool
    ensureCombinedFile(const std::vector<CombinedGrid>& grids,
                       std::string* path,
                       std::string* error,
                       bool* cancelled)
    {
        *cancelled = false;
        const std::shared_ptr<CombinedFile> file = combinedFileOf(grids);
        std::lock_guard<std::mutex> lock(file->mutex);
        if (file->failed) {
            *error = file->error;

            return false;
        }
        std::error_code ec;
        if (!file->path.empty() && std::filesystem::exists(file->path, ec)) {
            *path = file->path;

            return true;
        }
        const std::function<bool()> aborted = LiveTextureStore::currentExportAbort();
        const auto fail = [&](const std::string& message) {
            if (aborted && aborted()) {
                *cancelled = true;
            } else {
                file->failed = true;
                file->error = message;
            }
            *error = message;

            return false;
        };
        std::vector<GeoVDBGridConstPtr> read;
        std::vector<const openvdb::GridBase*> bases;
        std::vector<GeoVDBStoredGrid> stored;
        for (const CombinedGrid& grid : grids) {
            GeoVDBGridBaseConstPtr base;
            std::string readError;
            if (!geoReadVDBGrid(grid.source.file, grid.source.fieldName.GetString(), &base, &readError, std::max(grid.source.fieldIndex, 0), aborted) || !base) {
                return fail(readError.empty() ? (grid.source.file + ": the grid " + grid.source.fieldName.GetString() + " could not be read") : readError);
            }
            read.push_back(std::make_shared<const GeoVDBGrid>(base));
            bases.push_back(base.get());
            stored.push_back(GeoVDBStoredGrid { read.back().get(), grid.storedName });
        }
        const GeoVDBGridConstPtr ones = geoVDBOnesGrid(bases);
        if (!ones) {
            return fail("every grid of the volume is empty");
        }
        stored.push_back(GeoVDBStoredGrid { ones.get(), kGeoVDBOnesGridName });
        std::string writeError;
        if (!geoEnsureVDBFile(stored, geoVDBCacheDirectory(), path, &writeError, aborted)) {
            return fail(writeError.empty() ? std::string("the file could not be written to ") + geoVDBCacheDirectory() : writeError);
        }
        file->path = *path;

        return true;
    } // ensureCombinedFile

    // Whether making the combined file of grids failed for a reason other than a cancel, with why.
    bool
    combinedFileFailed(const std::vector<CombinedGrid>& grids,
                       std::string* error)
    {
        const std::shared_ptr<CombinedFile> file = combinedFileOf(grids);
        std::lock_guard<std::mutex> lock(file->mutex);
        *error = file->error;

        return file->failed;
    }

    // By volume path, why its combined file could not be made, for the render's warning.
    std::mutex&
    getFailuresMutex()
    {
        static std::mutex mutex;

        return mutex;
    }

    std::map<SdfPath, std::string>&
    getFailures()
    {
        static std::map<SdfPath, std::string> failures;

        return failures;
    }

    void
    noteFailure(const SdfPath& volume,
                const std::string& error)
    {
        std::lock_guard<std::mutex> lock(getFailuresMutex());
        getFailures()[volume] = error;
    }

    void
    forgetFailure(const SdfPath& volume)
    {
        std::lock_guard<std::mutex> lock(getFailuresMutex());
        getFailures().erase(volume);
    }

    void
    forgetFailuresUnder(const SdfPath& path)
    {
        std::lock_guard<std::mutex> lock(getFailuresMutex());
        std::map<SdfPath, std::string>& failures = getFailures();
        for (std::map<SdfPath, std::string>::iterator it = failures.lower_bound(path); (it != failures.end()) && it->first.HasPrefix(path);) {
            it = failures.erase(it);
        }
    }

    HdContainerDataSourceHandle
    fieldReading(const HdContainerDataSourceHandle& fieldSource,
                 const std::string& file,
                 const TfToken& fieldName)
    {
        const HdContainerDataSourceHandle base = fieldSource ? fieldSource : HdRetainedContainerDataSource::New();
        const HdDataSourceLocator locator = HdVolumeFieldSchema::GetDefaultLocator();

        return HdContainerDataSourceEditor(base)
            .Set(locator.Append(HdVolumeFieldSchemaTokens->filePath), HdRetainedTypedSampledDataSource<SdfAssetPath>::New(SdfAssetPath(file, file)))
            .Set(locator.Append(HdVolumeFieldSchemaTokens->fieldName), HdRetainedTypedSampledDataSource<TfToken>::New(fieldName))
            .Set(locator.Append(HdVolumeFieldSchemaTokens->fieldIndex), HdRetainedTypedSampledDataSource<int>::New(0))
            .Finish();
    }

    HdContainerDataSourceHandle
    onesFieldReading(const std::string& file)
    {
        static const TfToken kFloat3("float3");
        const HdDataSourceBaseHandle field = HdVolumeFieldSchema::Builder()
                                                 .SetFilePath(HdRetainedTypedSampledDataSource<SdfAssetPath>::New(SdfAssetPath(file, file)))
                                                 .SetFieldName(HdRetainedTypedSampledDataSource<TfToken>::New(getOnesFieldPrimName()))
                                                 .SetFieldIndex(HdRetainedTypedSampledDataSource<int>::New(0))
                                                 .SetFieldDataType(HdRetainedTypedSampledDataSource<TfToken>::New(kFloat3))
                                                 .Build();

        return HdRetainedContainerDataSource::New(HdVolumeFieldSchema::GetSchemaToken(), field);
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
            if (isFieldPrimPath(path)) {
                HdSceneIndexPrim field = getFieldPrim(path);
                if (field.dataSource) {
                    return field;
                }
            }
            HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
            if ((prim.primType != HdPrimTypeTokens->volume) || !prim.dataSource) {
                return prim;
            }
            DelegateSupport::FieldPlan plan;
            std::map<TfToken, SdfPath> fieldPaths = keptFields(path, prim.dataSource, &plan, true);
            const SdfPath material = boundMaterial(prim.dataSource);
            const bool unusable = !material.IsEmpty() && lacksVolumeShader(_GetInputSceneIndex()->GetPrim(material));
            const bool bindEmission = fieldPaths.count(getEmissionToken()) && (material.IsEmpty() || unusable);
            const bool unbind = unusable && !bindEmission;
            noteUnusable(path, unusable ? material : SdfPath());
            const std::map<SdfPath, SdfPath> copies = copiesFor(path, prim.dataSource);
            const OnesPlan ones = cachedOnesPlan(path, prim.dataSource, fieldPaths, plan);
            if (!ones.onesPrim.IsEmpty()) {
                for (const std::pair<const TfToken, CombinedGrid>& field : ones.combined) {
                    fieldPaths[field.first] = getCombinedFieldPath(path, field.first);
                }
                fieldPaths[getEmissionToken()] = ones.onesPrim;
            }
            const bool rebind = !plan.leftOut.empty() || !plan.density.IsEmpty() || !ones.onesPrim.IsEmpty();
            if (!rebind && !bindEmission && !unbind && copies.empty()) {
                return prim;
            }
            HdContainerDataSourceEditor editor(prim.dataSource);
            if (rebind) {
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
            } else if (unbind) {
                editor.Set(HdMaterialBindingsSchema::GetDefaultLocator(), HdRetainedContainerDataSource::New());
            }
            if (!copies.empty() && !bindEmission && !unbind) {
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
                for (const SdfPath& field : fieldPrimsOf(path, prim.dataSource)) {
                    children.push_back(field);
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
                forgetPlans();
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
                forgetPlans();
                for (const HdSceneIndexObserver::RemovedPrimEntry& entry : entries) {
                    if (getScopePath().HasPrefix(entry.primPath)) {
                        _announced = false;
                    }
                    forgetFailuresUnder(entry.primPath);
                    for (std::map<SdfPath, std::set<SdfPath>>::iterator it = _volumeInputs.lower_bound(entry.primPath); (it != _volumeInputs.end()) && it->first.HasPrefix(entry.primPath);) {
                        for (const SdfPath& input : it->second) {
                            forgetUser(input, it->first);
                        }
                        it = _volumeInputs.erase(it);
                    }
                    for (std::map<SdfPath, SdfPath>::iterator it = _unusableMaterials.lower_bound(entry.primPath); (it != _unusableMaterials.end()) && it->first.HasPrefix(entry.primPath);) {
                        it = _unusableMaterials.erase(it);
                    }
                    // The copies are below their volume, so they went with it.
                    for (std::map<SdfPath, std::set<SdfPath>>::iterator it = _volumeMaterials.lower_bound(entry.primPath); (it != _volumeMaterials.end()) && it->first.HasPrefix(entry.primPath);) {
                        for (const SdfPath& material : it->second) {
                            forgetMaterialUser(material, it->first);
                        }
                        _volumeCopies.erase(it->first);
                        it = _volumeMaterials.erase(it);
                    }
                    for (std::map<SdfPath, std::set<SdfPath>>::iterator it = _volumeFieldPrims.lower_bound(entry.primPath); (it != _volumeFieldPrims.end()) && it->first.HasPrefix(entry.primPath);) {
                        it = _volumeFieldPrims.erase(it);
                    }
                }
                for (const HdSceneIndexObserver::RemovedPrimEntry& entry : entries) {
                    for (std::map<SdfPath, std::set<SdfPath>>::const_iterator it = _inputUsers.lower_bound(entry.primPath); (it != _inputUsers.end()) && it->first.HasPrefix(entry.primPath); ++it) {
                        dirtyUsersOf(it->first, &dirtied);
                        volumesWithCopiesUsing(it->first, &changed);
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
            static const HdDataSourceLocatorSet kInputs = { HdVolumeFieldSchema::GetDefaultLocator(), HdMaterialSchema::GetDefaultLocator() };
            HdSceneIndexObserver::DirtiedPrimEntries dirtied;
            std::set<SdfPath> rebound;
            std::set<SdfPath> changed;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                forgetPlans();
                for (const HdSceneIndexObserver::DirtiedPrimEntry& entry : entries) {
                    if (entry.dirtyLocators.Intersects(kInputs)) {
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

        /*
         * The volume's fields as MoonRay is given them, by binding: those planFields() keeps, the
         * one it picks bound as density too. With note, the fields are noted as the volume's.
         */
        std::map<TfToken, SdfPath> keptFields(const SdfPath& volume,
                                              const HdContainerDataSourceHandle& volumeSource,
                                              DelegateSupport::FieldPlan* plan,
                                              bool note) const
        {
            std::vector<DelegateSupport::FieldGrid> fields;
            std::map<TfToken, SdfPath> fieldPaths;
            const HdVolumeFieldBindingSchema fieldBindings = HdVolumeFieldBindingSchema::GetFromParent(volumeSource);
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
            if (note) {
                noteVolume(volume, inputsOf(fieldPaths, volumeSource));
            }
            *plan = DelegateSupport::planFields(fields, DelegateSupport::VolumeLimits::moonRay());
            for (const TfToken& name : plan->leftOut) {
                fieldPaths.erase(name);
            }
            if (!plan->density.IsEmpty()) {
                fieldPaths[getDensityToken()] = fieldPaths[plan->density];
            }

            return fieldPaths;
        }

        /*
         * How a volume bound to a material whose emission colour comes from maps (Ramp, Blackbody, or a
         * second or scatter emission) gets the emission grid of ones its emission
         * colour multiplies. Its emission is bound to onesPrim, empty for a volume that keeps its
         * fields. When every field reads one file holding the ones grid, as a served volume's
         * do, onesPrim reads it from servedFile; otherwise the other kept fields, by binding, are
         * rebound to prims reading the grids of a combined file written with the ones grid. That
         * file also stores, under their bindings, the grids no prim of it is bound to, the one
         * bound as emission and those left out, as the material's maps read grids by binding name.
         * A volume whose combined file could not be made keeps its fields.
         */
        struct OnesPlan {
            SdfPath onesPrim;
            std::string servedFile;
            std::map<TfToken, CombinedGrid> combined;
            std::vector<CombinedGrid> storedOnly;
        };

        OnesPlan onesPlanFor(const SdfPath& volume,
                             const HdContainerDataSourceHandle& volumeSource,
                             const std::map<TfToken, SdfPath>& fieldPaths,
                             const DelegateSupport::FieldPlan& plan) const
        {
            OnesPlan ones;
            bool mapEmission = false;
            for (const SdfPath& material : boundMaterials(volumeSource)) {
                const HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(material);
                if ((prim.primType == HdPrimTypeTokens->material) && isMoonRayMapEmission(prim.dataSource)) {
                    mapEmission = true;
                    break;
                }
            }
            if (!mapEmission) {
                return ones;
            }
            std::set<std::string> files;
            for (const std::pair<const TfToken, SdfPath>& field : fieldPaths) {
                if (field.first == getEmissionToken()) {
                    continue;
                }
                FieldSource source;
                if (!readSource(_GetInputSceneIndex()->GetPrim(field.second).dataSource, &source)) {
                    return OnesPlan();
                }
                files.insert(source.file);
                // The density planFields() picks is stored once, under its own binding.
                const TfToken& stored = ((field.first == getDensityToken()) && !plan.density.IsEmpty()) ? plan.density : field.first;
                ones.combined[field.first] = CombinedGrid { source, stored.GetString() };
            }
            if (ones.combined.empty()) {
                return OnesPlan();
            }
            const HdVolumeFieldBindingSchema fieldBindings = HdVolumeFieldBindingSchema::GetFromParent(volumeSource);
            for (const TfToken& name : fieldBindings.GetVolumeFieldBindingNames()) {
                const HdPathDataSourceHandle target = fieldBindings.GetVolumeFieldBinding(name);
                const SdfPath fieldPath = target ? target->GetTypedValue(0.f) : SdfPath();
                FieldSource source;
                if (fieldPath.IsEmpty() || ones.combined.count(name) || !readSource(_GetInputSceneIndex()->GetPrim(fieldPath).dataSource, &source)) {
                    continue;
                }
                files.insert(source.file);
                ones.storedOnly.push_back(CombinedGrid { source, name.GetString() });
            }
            ones.onesPrim = volume.AppendChild(getOnesFieldPrimName());
            if ((files.size() == 1) && holdsOnesGrid(*files.begin())) {
                ones.servedFile = *files.begin();
                ones.combined.clear();
                ones.storedOnly.clear();
                forgetFailure(volume);

                return ones;
            }
            std::string error;
            if (combinedFileFailed(combinedGrids(ones), &error)) {
                noteFailure(volume, error);

                return OnesPlan();
            }
            forgetFailure(volume);

            return ones;
        }

        // onesPlanFor(), kept by volume until the next change the filter hears of.
        OnesPlan cachedOnesPlan(const SdfPath& volume,
                                const HdContainerDataSourceHandle& volumeSource,
                                const std::map<TfToken, SdfPath>& fieldPaths,
                                const DelegateSupport::FieldPlan& plan) const
        {
            std::uint64_t generation = 0;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                const std::map<SdfPath, OnesPlan>::const_iterator known = _onesPlans.find(volume);
                if (known != _onesPlans.end()) {
                    return known->second;
                }
                generation = _plansGeneration;
            }
            const OnesPlan ones = onesPlanFor(volume, volumeSource, fieldPaths, plan);
            std::lock_guard<std::mutex> lock(_mutex);
            // A change heard while it was made may have made it stale.
            if (generation == _plansGeneration) {
                _onesPlans[volume] = ones;
            }

            return ones;
        }

        // Needs _mutex.
        void forgetPlans() const
        {
            _onesPlans.clear();
            ++_plansGeneration;
        }

        static SdfPath getCombinedFieldPath(const SdfPath& volume,
                                            const TfToken& binding)
        {
            return volume.AppendChild(TfToken(getCombinedFieldPrefix() + TfMakeValidIdentifier(binding.GetString())));
        }

        static bool isFieldPrimPath(const SdfPath& path)
        {
            return path.IsPrimPath() && ((path.GetNameToken() == getOnesFieldPrimName()) || TfStringStartsWith(path.GetName(), getCombinedFieldPrefix()));
        }

        // The combined file's grids, each stored once.
        static std::vector<CombinedGrid> combinedGrids(const OnesPlan& ones)
        {
            std::vector<CombinedGrid> grids;
            std::set<std::string> stored;
            for (const std::pair<const TfToken, CombinedGrid>& field : ones.combined) {
                if (stored.insert(field.second.storedName).second) {
                    grids.push_back(field.second);
                }
            }
            for (const CombinedGrid& grid : ones.storedOnly) {
                if (stored.insert(grid.storedName).second) {
                    grids.push_back(grid);
                }
            }

            return grids;
        }

        std::set<SdfPath> fieldPrimsOf(const SdfPath& volume,
                                       const HdContainerDataSourceHandle& volumeSource) const
        {
            std::set<SdfPath> prims;
            DelegateSupport::FieldPlan plan;
            const std::map<TfToken, SdfPath> fieldPaths = keptFields(volume, volumeSource, &plan, false);
            const OnesPlan ones = cachedOnesPlan(volume, volumeSource, fieldPaths, plan);
            if (ones.onesPrim.IsEmpty()) {
                return prims;
            }
            prims.insert(ones.onesPrim);
            for (const std::pair<const TfToken, CombinedGrid>& field : ones.combined) {
                prims.insert(getCombinedFieldPath(volume, field.first));
            }

            return prims;
        }

        HdSceneIndexPrim getFieldPrim(const SdfPath& path) const
        {
            const SdfPath volume = path.GetParentPath();
            const HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(volume);
            if ((prim.primType != HdPrimTypeTokens->volume) || !prim.dataSource) {
                return HdSceneIndexPrim();
            }
            DelegateSupport::FieldPlan plan;
            const std::map<TfToken, SdfPath> fieldPaths = keptFields(volume, prim.dataSource, &plan, false);
            const OnesPlan ones = cachedOnesPlan(volume, prim.dataSource, fieldPaths, plan);
            if (ones.onesPrim.IsEmpty()) {
                return HdSceneIndexPrim();
            }
            const bool isOnes = (path == ones.onesPrim);
            std::map<TfToken, CombinedGrid>::const_iterator combined = ones.combined.end();
            for (std::map<TfToken, CombinedGrid>::const_iterator it = ones.combined.begin(); it != ones.combined.end(); ++it) {
                if (getCombinedFieldPath(volume, it->first) == path) {
                    combined = it;
                    break;
                }
            }
            if (!isOnes && (combined == ones.combined.end())) {
                return HdSceneIndexPrim();
            }
            std::string file = ones.servedFile;
            if (file.empty()) {
                std::string error;
                bool cancelled = false;
                if (!ensureCombinedFile(combinedGrids(ones), &file, &error, &cancelled)) {
                    file.clear();
                    if (!cancelled) {
                        // hdMoonray syncs field prims before the volumes binding them, so the
                        // volume, planned again, keeps its own fields in this same sync.
                        noteFailure(volume, error);
                        std::lock_guard<std::mutex> lock(_mutex);
                        forgetPlans();
                    }
                }
            }
            if (isOnes) {
                return { getOpenVdbAssetType(), file.empty() ? HdContainerDataSourceHandle(HdRetainedContainerDataSource::New()) : onesFieldReading(file) };
            }
            const HdContainerDataSourceHandle source = _GetInputSceneIndex()->GetPrim(fieldPaths.at(combined->first)).dataSource;
            if (file.empty()) {
                return { getOpenVdbAssetType(), source };
            }

            return { getOpenVdbAssetType(), fieldReading(source, file, TfToken(combined->second.storedName)) };
        } // getFieldPrim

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
            std::set<SdfPath> fieldPrims;
            if ((prim.primType == HdPrimTypeTokens->volume) && prim.dataSource) {
                copies = copiesFor(volume, prim.dataSource);
                fieldPrims = fieldPrimsOf(volume, prim.dataSource);
                std::map<TfToken, SdfPath> fieldPaths;
                const HdVolumeFieldBindingSchema fieldBindings = HdVolumeFieldBindingSchema::GetFromParent(prim.dataSource);
                for (const TfToken& name : fieldBindings.GetVolumeFieldBindingNames()) {
                    const HdPathDataSourceHandle target = fieldBindings.GetVolumeFieldBinding(name);
                    if (target && !target->GetTypedValue(0.f).IsEmpty()) {
                        fieldPaths[name] = target->GetTypedValue(0.f);
                    }
                }
                noteVolume(volume, inputsOf(fieldPaths, prim.dataSource));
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
            std::set<SdfPath>& previousFields = _volumeFieldPrims[volume];
            for (const SdfPath& field : previousFields) {
                if (!fieldPrims.count(field)) {
                    changes->removed.emplace_back(field);
                }
            }
            for (const SdfPath& field : fieldPrims) {
                if (volumeAdded || !previousFields.count(field)) {
                    changes->added.emplace_back(field, getOpenVdbAssetType());
                } else if (refresh) {
                    changes->dirtied.emplace_back(field, HdVolumeFieldSchema::GetDefaultLocator());
                }
            }
            if ((previousFields != fieldPrims) && !volumeAdded) {
                changes->dirtied.emplace_back(volume, HdVolumeFieldBindingSchema::GetDefaultLocator());
            }
            if (fieldPrims.empty()) {
                _volumeFieldPrims.erase(volume);
            } else {
                previousFields = fieldPrims;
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

        // Needs _mutex. The volumes with copies or field prims that read input, which may change them.
        void volumesWithCopiesUsing(const SdfPath& input,
                                    std::set<SdfPath>* volumes) const
        {
            std::map<SdfPath, std::set<SdfPath>>::const_iterator users = _inputUsers.find(input);
            if (users == _inputUsers.end()) {
                return;
            }
            for (const SdfPath& volume : users->second) {
                if (_volumeCopies.count(volume) || _volumeFieldPrims.count(volume)) {
                    volumes->insert(volume);
                }
            }
        }

        // The field and material prims a volume reads, for noteVolume().
        static std::set<SdfPath> inputsOf(const std::map<TfToken, SdfPath>& fieldPaths,
                                          const HdContainerDataSourceHandle& volumeSource)
        {
            std::set<SdfPath> inputs = boundMaterials(volumeSource);
            for (const std::pair<const TfToken, SdfPath>& field : fieldPaths) {
                inputs.insert(field.second);
            }

            return inputs;
        }

        // Notes the field and material prims a volume reads, a change of which may change what is
        // kept of the volume or the material it is bound to.
        void noteVolume(const SdfPath& volume,
                        const std::set<SdfPath>& inputs) const
        {
            std::lock_guard<std::mutex> lock(_mutex);
            std::map<SdfPath, std::set<SdfPath>>::iterator previous = _volumeInputs.find(volume);
            if (previous != _volumeInputs.end()) {
                if (previous->second == inputs) {
                    return;
                }
                for (const SdfPath& input : previous->second) {
                    forgetUser(input, volume);
                }
            }
            for (const SdfPath& input : inputs) {
                _inputUsers[input].insert(volume);
            }
            _volumeInputs[volume] = inputs;
        }

        // Needs _mutex.
        void forgetUser(const SdfPath& input,
                        const SdfPath& volume) const
        {
            std::map<SdfPath, std::set<SdfPath>>::iterator users = _inputUsers.find(input);
            if (users == _inputUsers.end()) {
                return;
            }
            users->second.erase(volume);
            if (users->second.empty()) {
                _inputUsers.erase(users);
            }
        }

        // Needs _mutex.
        void dirtyUsersOf(const SdfPath& input,
                          HdSceneIndexObserver::DirtiedPrimEntries* dirtied) const
        {
            std::map<SdfPath, std::set<SdfPath>>::const_iterator users = _inputUsers.find(input);
            if (users == _inputUsers.end()) {
                return;
            }
            const HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(input);
            // A material that has a volume shader and had one leaves the binding as it was, so an
            // ordinary material's changes reach MoonRay without dirtying its volumes.
            const bool keepsVolumeShader = (prim.primType == HdPrimTypeTokens->material) && !lacksVolumeShader(prim);
            for (const SdfPath& volume : users->second) {
                if (keepsVolumeShader) {
                    const std::map<SdfPath, SdfPath>::const_iterator unusable = _unusableMaterials.find(volume);
                    if ((unusable == _unusableMaterials.end()) || (unusable->second != input)) {
                        continue;
                    }
                }
                dirtied->emplace_back(volume, HdDataSourceLocatorSet { HdMaterialBindingsSchema::GetDefaultLocator(), HdVolumeFieldBindingSchema::GetDefaultLocator() });
            }
        }

        // Notes the material bound to volume that has no volume shader, or that it has none such.
        void noteUnusable(const SdfPath& volume,
                          const SdfPath& material) const
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (material.IsEmpty()) {
                _unusableMaterials.erase(volume);
            } else {
                _unusableMaterials[volume] = material;
            }
        }

        const HdContainerDataSourceHandle _emissionMaterial;
        mutable std::mutex _mutex;
        bool _announced = false;
        // Ordered, so that everything below a removed prim is one range.
        mutable std::map<SdfPath, std::set<SdfPath>> _volumeInputs;
        mutable std::map<SdfPath, std::set<SdfPath>> _inputUsers;
        // By volume, the bound material GetPrim() last found without a volume shader.
        mutable std::map<SdfPath, SdfPath> _unusableMaterials;
        mutable std::map<SdfPath, std::set<SdfPath>> _volumeMaterials;
        mutable std::map<SdfPath, std::set<SdfPath>> _materialUsers;
        // By volume, the copies announced for it, by source material.
        mutable std::map<SdfPath, std::map<SdfPath, SdfPath>> _volumeCopies;
        // By volume, the field prims announced for it.
        mutable std::map<SdfPath, std::set<SdfPath>> _volumeFieldPrims;
        // Any change heard can change a plan, through the volume, its fields or its materials, so
        // every one forgets them all; the generation tells a plan made across a change.
        mutable std::map<SdfPath, OnesPlan> _onesPlans;
        mutable std::uint64_t _plansGeneration = 0;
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
std::string
warningText(const std::function<bool(const SdfPath&)>& shown)
{
    std::lock_guard<std::mutex> lock(getFailuresMutex());
    std::string text;
    for (const std::pair<const SdfPath, std::string>& failure : getFailures()) {
        if (shown && !shown(failure.first)) {
            continue;
        }
        if (!text.empty()) {
            text += '\n';
        }
        text += "MoonRay renders " + failure.first.GetString() + " without its emission colour: its grids could not be gathered into one file (" + failure.second + ").";
    }

    return text;
}
} // namespace MoonRayVolumeFields

NATRON_NAMESPACE_EXIT
