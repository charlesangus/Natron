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
#include "StormVolumeDefaultMaterial.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include <string>

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialConnectionSchema.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialNodeParameterSchema.h>
#include <pxr/imaging/hd/materialNodeSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/volumeFieldBindingSchema.h>
#include <pxr/imaging/hd/volumeFieldSchema.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdr/registry.h>

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Nodes/Scene/USDVolumeMaterial.h"
#include "Engine/Nodes/Scene/VolumeFields.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace StormVolumeDefaultMaterial {
namespace {
    // The plugInfo displayName of HdStormRendererPlugin, which is what the registry keys renderers by.
    const char kStormDisplayName[] = "GL";

    const float kAlbedo = 0.8f;
    const float kEmissionStrength = 1.f;

    const SdfPath&
    getScopePath()
    {
        static const SdfPath path("/__NatronDefaults");

        return path;
    }

    bool
    isScalarFloat(const TfToken& dataType)
    {
        static const TfToken kHalf("half");
        static const TfToken kFloat("float");
        static const TfToken kDouble("double");

        return (dataType == kHalf) || (dataType == kFloat) || (dataType == kDouble);
    }

    bool
    readsLevelSet(const HdVolumeFieldSchema& schema)
    {
        const HdAssetPathDataSourceHandle filePath = schema.GetFilePath();
        const HdTokenDataSourceHandle fieldName = schema.GetFieldName();
        if (!filePath || !fieldName) {
            return false;
        }
        const SdfAssetPath asset = filePath->GetTypedValue(0.f);
        const std::string& path = asset.GetResolvedPath().empty() ? asset.GetAssetPath() : asset.GetResolvedPath();
        if (path.empty()) {
            return false;
        }
        const HdIntDataSourceHandle fieldIndex = schema.GetFieldIndex();
        std::vector<VolumeFields::Grid> grids;
        std::string error;
        if (!VolumeFields::readGridsCached(path, &grids, &error)) {
            return false;
        }
        static const std::string kLevelSet("level set");
        const std::vector<const VolumeFields::Grid*> bound = VolumeFields::boundGrids(grids, fieldName->GetTypedValue(0.f).GetString(), fieldIndex ? fieldIndex->GetTypedValue(0.f) : -1);
        for (const VolumeFields::Grid* grid : bound) {
            if (grid->gridClass != kLevelSet) {
                return false;
            }
        }

        return !bound.empty();
    }

    HdDataSourceBaseHandle
    parameter(const VtValue& value)
    {
        return HdMaterialNodeParameterSchema::Builder().SetValue(HdRetainedSampledDataSource::New(value)).Build();
    }

    HdDataSourceBaseHandle
    connection(const SdfPath& node,
               const TfToken& output)
    {
        return HdMaterialConnectionSchema::Builder()
            .SetUpstreamNodePath(HdRetainedTypedSampledDataSource<TfToken>::New(node.GetToken()))
            .SetUpstreamNodeOutputName(HdRetainedTypedSampledDataSource<TfToken>::New(output))
            .Build();
    }

    HdDataSourceBaseHandle
    fieldReader(const TfToken& alias)
    {
        return HdMaterialNodeSchema::Builder()
            .SetNodeIdentifier(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("HwFieldReader_float")))
            .SetParameters(HdRetainedContainerDataSource::New(TfToken("fieldname"), parameter(VtValue(alias))))
            .Build();
    }

    // The node and parameter names are USDVolumeMaterial's Storm network's. With emission, the
    // emission field is coloured by the fire ramp USDVolumeMaterial's Emission Color Ramp has by
    // default; without, the density field is connected as the emission field though its strength
    // is 0: natronVolume.glslfx samples it at a point, which only a field reader's accessor takes.
    // density scales the density field; at 0 the volume only glows.
    HdContainerDataSourceHandle
    buildMaterial(const TfToken& shaderId,
                  const SdfPath& material,
                  bool emission,
                  float density)
    {
        const SdfPath shader = material.AppendChild(TfToken(kUSDVolumeMaterialStormShader));
        const SdfPath densityReader = material.AppendChild(TfToken(kUSDVolumeMaterialStormDensityField));
        const SdfPath emissionReader = material.AppendChild(TfToken(kUSDVolumeMaterialStormEmissionField));
        const TfToken result("result");

        const HdDataSourceBaseHandle densityResult = connection(densityReader, result);
        const HdDataSourceBaseHandle densityField = HdRetainedSmallVectorDataSource::New(1, &densityResult);
        const HdDataSourceBaseHandle emissionResult = connection(emissionReader, result);
        const HdDataSourceBaseHandle emissionField = emission ? HdRetainedSmallVectorDataSource::New(1, &emissionResult) : densityField;
        // Every field input of the shader needs a reader for Storm to compile it; the second and
        // scatter emissions read the density at their default strength of 0.

        TfTokenVector shaderParams = {
            TfToken(kUSDVolumeMaterialParamDensity),
            TfToken(kUSDVolumeMaterialParamColor),
            TfToken(kUSDVolumeMaterialParamAbsorptionColor),
            TfToken(kUSDVolumeMaterialParamAnisotropy),
            TfToken(kUSDVolumeMaterialParamEmissionStrength),
            TfToken(kUSDVolumeMaterialParamEmissionColor),
        };
        std::vector<HdDataSourceBaseHandle> shaderValues = {
            parameter(VtValue(density)),
            parameter(VtValue(GfVec3f(kAlbedo))),
            parameter(VtValue(GfVec3f(0.f))),
            parameter(VtValue(0.f)),
            parameter(VtValue(emission ? kEmissionStrength : 0.f)),
            parameter(VtValue(GfVec3f(1.f))),
        };
        if (emission) {
            shaderParams.push_back(TfToken(kUSDVolumeMaterialStormUseEmissionRamp));
            shaderValues.push_back(parameter(VtValue(1.f)));
            shaderParams.push_back(TfToken(kUSDVolumeMaterialStormEmissionRangeMin));
            shaderValues.push_back(parameter(VtValue(0.f)));
            shaderParams.push_back(TfToken(kUSDVolumeMaterialStormEmissionRangeMax));
            shaderValues.push_back(parameter(VtValue(1.f)));
            const std::vector<USDVolumeMaterial::RampColor> stops = USDVolumeMaterial::sampleRamp(&USDVolumeMaterial::getFireRampColor, USDVolumeMaterial::kStormRampStops);
            for (std::size_t i = 0; i < stops.size(); ++i) {
                shaderParams.push_back(TfToken(USDVolumeMaterial::getStormRampStopName((int)i)));
                shaderValues.push_back(parameter(VtValue(GfVec3f(stops[i][0], stops[i][1], stops[i][2]))));
            }
        }
        const HdDataSourceBaseHandle shaderNode = HdMaterialNodeSchema::Builder()
                                                      .SetNodeIdentifier(HdRetainedTypedSampledDataSource<TfToken>::New(shaderId))
                                                      .SetParameters(HdRetainedContainerDataSource::New(shaderParams.size(), shaderParams.data(), shaderValues.data()))
                                                      .SetInputConnections(HdRetainedContainerDataSource::New(TfToken("densityField"), densityField, TfToken("emissionField"), emissionField,
                                                                                                              TfToken(kUSDVolumeMaterialStormSecondEmissionField), densityField,
                                                                                                              TfToken(kUSDVolumeMaterialStormScatterEmissionField), densityField))
                                                      .Build();

        const HdContainerDataSourceHandle nodes = emission ? HdRetainedContainerDataSource::New(shader.GetToken(), shaderNode, densityReader.GetToken(), fieldReader(getFieldAlias()), emissionReader.GetToken(), fieldReader(getEmissionFieldAlias()))
                                                           : HdRetainedContainerDataSource::New(shader.GetToken(), shaderNode, densityReader.GetToken(), fieldReader(getFieldAlias()));
        const TfToken volume = HdMaterialSchemaTokens->volume;
        const HdDataSourceBaseHandle network = HdMaterialNetworkSchema::Builder()
                                                   .SetNodes(nodes)
                                                   .SetTerminals(HdRetainedContainerDataSource::New(volume, connection(shader, volume)))
                                                   .Build();
        const TfToken context("glslfx");

        return HdRetainedContainerDataSource::New(HdMaterialSchema::GetSchemaToken(), HdMaterialSchema::BuildRetained(1, &context, &network));
    }

    /*
     * emissionField empty binds the material without emission; densityField empty binds the one
     * that only glows, its density reader reading the emission field.
     */
    HdContainerDataSourceHandle
    buildDefaultBindings(const SdfPath& densityField,
                         const SdfPath& emissionField)
    {
        const SdfPath& material = emissionField.IsEmpty() ? getMaterialPath() : (densityField.IsEmpty() ? getFireOnlyMaterialPath() : getEmissionMaterialPath());
        // Both the purpose Storm draws with and the one it resolves to it from, as Storm's binding
        // resolution may come before or after this filter.
        const TfToken purposes[] = { HdMaterialBindingsSchemaTokens->allPurpose, HdTokens->preview };
        const HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder()
                                                   .SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(material))
                                                   .Build();
        const HdDataSourceBaseHandle bindings[] = { binding, binding };
        const TfToken aliases[] = { getFieldAlias(), getEmissionFieldAlias() };
        const HdDataSourceBaseHandle targets[] = { HdRetainedTypedSampledDataSource<SdfPath>::New(densityField.IsEmpty() ? emissionField : densityField), HdRetainedTypedSampledDataSource<SdfPath>::New(emissionField) };

        return HdRetainedContainerDataSource::New(HdMaterialBindingsSchema::GetSchemaToken(),
                                                  HdMaterialBindingsSchema::BuildRetained(2, purposes, bindings),
                                                  HdVolumeFieldBindingSchema::GetSchemaToken(),
                                                  HdVolumeFieldBindingSchema::BuildRetained(emissionField.IsEmpty() ? 1 : 2, aliases, targets));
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

    class DefaultMaterialFilter;
    typedef TfRefPtr<DefaultMaterialFilter> DefaultMaterialFilterRefPtr;

    class DefaultMaterialFilter
        : public HdSingleInputFilteringSceneIndexBase {
    public:
        static DefaultMaterialFilterRefPtr New(const HdSceneIndexBaseRefPtr& input,
                                               const TfToken& shaderId)
        {
            return TfCreateRefPtr(new DefaultMaterialFilter(input, shaderId));
        }

        HdSceneIndexPrim GetPrim(const SdfPath& path) const override
        {
            if (path == getMaterialPath()) {
                return { HdPrimTypeTokens->material, _material };
            }
            if (path == getEmissionMaterialPath()) {
                return { HdPrimTypeTokens->material, _emissionMaterial };
            }
            if (path == getFireOnlyMaterialPath()) {
                return { HdPrimTypeTokens->material, _fireOnlyMaterial };
            }
            if (path == getScopePath()) {
                return { TfToken(), HdRetainedContainerDataSource::New() };
            }
            HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
            if ((prim.primType != HdPrimTypeTokens->volume) || !prim.dataSource) {
                return prim;
            }
            if (hasBinding(prim.dataSource)) {
                forgetVolume(path);

                return prim;
            }
            std::vector<Field> fields;
            std::map<TfToken, SdfPath> fieldPaths;
            const HdVolumeFieldBindingSchema fieldBindings = HdVolumeFieldBindingSchema::GetFromParent(prim.dataSource);
            for (const TfToken& name : fieldBindings.GetVolumeFieldBindingNames()) {
                const HdPathDataSourceHandle target = fieldBindings.GetVolumeFieldBinding(name);
                const SdfPath fieldPath = target ? target->GetTypedValue(0.f) : SdfPath();
                if ((name == getFieldAlias()) || (name == getEmissionFieldAlias()) || fieldPath.IsEmpty()) {
                    continue;
                }
                Field field;
                field.name = name;
                const HdVolumeFieldSchema schema = HdVolumeFieldSchema::GetFromParent(_GetInputSceneIndex()->GetPrim(fieldPath).dataSource);
                const HdTokenDataSourceHandle dataType = schema.GetFieldDataType();
                if (dataType) {
                    field.dataType = dataType->GetTypedValue(0.f);
                }
                field.isLevelSet = readsLevelSet(schema);
                fields.push_back(field);
                fieldPaths[name] = fieldPath;
            }
            noteVolume(path, fieldPaths);
            const TfToken chosen = chooseField(fields);
            const TfToken emission = chooseEmissionField(fields, chosen);
            if (chosen.IsEmpty() && emission.IsEmpty()) {
                return prim;
            }
            prim.dataSource = HdOverlayContainerDataSource::New(buildDefaultBindings(chosen.IsEmpty() ? SdfPath() : fieldPaths[chosen], emission.IsEmpty() ? SdfPath() : fieldPaths[emission]), prim.dataSource);

            return prim;
        }

        SdfPathVector GetChildPrimPaths(const SdfPath& path) const override
        {
            if ((path == getMaterialPath()) || (path == getEmissionMaterialPath()) || (path == getFireOnlyMaterialPath())) {
                return SdfPathVector();
            }
            if (path == getScopePath()) {
                return SdfPathVector { getMaterialPath(), getEmissionMaterialPath(), getFireOnlyMaterialPath() };
            }
            SdfPathVector children = _GetInputSceneIndex()->GetChildPrimPaths(path);
            if (path.IsAbsoluteRootPath() && (std::find(children.begin(), children.end(), getScopePath()) == children.end())) {
                children.push_back(getScopePath());
            }

            return children;
        }

    protected:
        void _PrimsAdded(const HdSceneIndexBase& /*sender*/,
                         const HdSceneIndexObserver::AddedPrimEntries& entries) override
        {
            HdSceneIndexObserver::DirtiedPrimEntries dirtied;
            bool announce = false;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                for (const HdSceneIndexObserver::AddedPrimEntry& entry : entries) {
                    if (!_announced && (entry.primType == HdPrimTypeTokens->volume)) {
                        _announced = true;
                        announce = true;
                    }
                    dirtyUsersOf(entry.primPath, &dirtied);
                }
            }
            if (announce) {
                // After the volumes, so that a filter pruning unbound materials sees them bound first.
                HdSceneIndexObserver::AddedPrimEntries added(entries);
                added.emplace_back(getScopePath(), TfToken());
                added.emplace_back(getMaterialPath(), HdPrimTypeTokens->material);
                added.emplace_back(getEmissionMaterialPath(), HdPrimTypeTokens->material);
                added.emplace_back(getFireOnlyMaterialPath(), HdPrimTypeTokens->material);
                _SendPrimsAdded(added);
            } else {
                _SendPrimsAdded(entries);
            }
            if (!dirtied.empty()) {
                _SendPrimsDirtied(dirtied);
            }
        }

        void _PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                           const HdSceneIndexObserver::RemovedPrimEntries& entries) override
        {
            _SendPrimsRemoved(entries);
            HdSceneIndexObserver::DirtiedPrimEntries dirtied;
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
                }
                for (const HdSceneIndexObserver::RemovedPrimEntry& entry : entries) {
                    for (std::map<SdfPath, std::set<SdfPath>>::const_iterator it = _fieldUsers.lower_bound(entry.primPath); (it != _fieldUsers.end()) && it->first.HasPrefix(entry.primPath); ++it) {
                        dirtyUsersOf(it->first, &dirtied);
                    }
                }
            }
            if (!dirtied.empty()) {
                _SendPrimsDirtied(dirtied);
            }
        }

        void _PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                           const HdSceneIndexObserver::DirtiedPrimEntries& entries) override
        {
            // The default binding depends on the field bindings and the field bindings it adds on
            // the material bindings, so a dirty of either dirties both.
            static const HdDataSourceLocatorSet kBindings = { HdMaterialBindingsSchema::GetDefaultLocator(), HdVolumeFieldBindingSchema::GetDefaultLocator() };
            HdSceneIndexObserver::DirtiedPrimEntries dirtied;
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
            {
                std::lock_guard<std::mutex> lock(_mutex);
                if (_fieldUsers.empty()) {
                    return;
                }
                for (const HdSceneIndexObserver::DirtiedPrimEntry& entry : entries) {
                    if (entry.dirtyLocators.Intersects(HdVolumeFieldSchema::GetDefaultLocator())) {
                        dirtyUsersOf(entry.primPath, &dirtied);
                    }
                }
            }
            if (!dirtied.empty()) {
                _SendPrimsDirtied(dirtied);
            }
        }

    private:
        DefaultMaterialFilter(const HdSceneIndexBaseRefPtr& input,
                              const TfToken& shaderId)
            : HdSingleInputFilteringSceneIndexBase(input)
            , _material(buildMaterial(shaderId, getMaterialPath(), false, 1.f))
            , _emissionMaterial(buildMaterial(shaderId, getEmissionMaterialPath(), true, 1.f))
            , _fireOnlyMaterial(buildMaterial(shaderId, getFireOnlyMaterialPath(), true, 0.f))
        {
            SetDisplayName("Natron: default material for unbound volumes");
        }

        // Notes the fields of an unbound volume, whose default binding a change of one may change.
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

        void forgetVolume(const SdfPath& volume) const
        {
            std::lock_guard<std::mutex> lock(_mutex);
            std::map<SdfPath, std::set<SdfPath>>::iterator previous = _volumeFields.find(volume);
            if (previous == _volumeFields.end()) {
                return;
            }
            for (const SdfPath& field : previous->second) {
                forgetUser(field, volume);
            }
            _volumeFields.erase(previous);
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

        const HdContainerDataSourceHandle _material;
        const HdContainerDataSourceHandle _emissionMaterial;
        const HdContainerDataSourceHandle _fireOnlyMaterial;
        mutable std::mutex _mutex;
        bool _announced = false;
        // Ordered, so that everything below a removed prim is one range.
        mutable std::map<SdfPath, std::set<SdfPath>> _volumeFields;
        mutable std::map<SdfPath, std::set<SdfPath>> _fieldUsers;
    };

    // Empty when the installation lacks the shader or Sdr cannot parse it.
    const TfToken&
    getShaderId()
    {
        static const TfToken id = []() {
            const std::string path = USDVolumeMaterial::getShaderPath();
            if (path.empty()) {
                return TfToken();
            }
            const SdrShaderNodeConstPtr node = SdrRegistry::GetInstance().GetShaderNodeFromAsset(SdfAssetPath(path), SdrTokenMap(), TfToken(), TfToken("glslfx"));

            return node ? node->GetIdentifier() : TfToken();
        }();

        return id;
    }
} // anonymous namespace

namespace {
    const char* const kEmissionNames[] = { "emission", "flame", "flames", "fire" };

    bool
    isEmissionName(const TfToken& name)
    {
        const std::string lower = TfStringToLower(name.GetString());
        for (const char* candidate : kEmissionNames) {
            if (lower == candidate) {
                return true;
            }
        }

        return false;
    }
} // anonymous namespace

TfToken
chooseField(const std::vector<Field>& fields,
            bool takeEmissionNames)
{
    static const TfToken kDensity("density");
    std::vector<Field> ordered;
    for (const Field& field : fields) {
        if (field.isLevelSet || (field.name == kGeoVDBOnesGridName)) {
            continue;
        }
        if (field.name == kDensity) {
            return field.name;
        }
        if (takeEmissionNames || !isEmissionName(field.name)) {
            ordered.push_back(field);
        }
    }
    std::sort(ordered.begin(), ordered.end(), [](const Field& a, const Field& b) { return TfDictionaryLessThan()(a.name.GetString(), b.name.GetString()); });
    for (const Field& field : ordered) {
        if (isScalarFloat(field.dataType)) {
            return field.name;
        }
    }
    for (const Field& field : ordered) {
        if (field.dataType.IsEmpty()) {
            return field.name;
        }
    }

    return TfToken();
}

TfToken
chooseEmissionField(const std::vector<Field>& fields,
                    const TfToken& densityField)
{
    for (const char* name : kEmissionNames) {
        for (const Field& field : fields) {
            if (field.isLevelSet || (field.name == densityField) || (field.name == kGeoVDBOnesGridName) || !(isScalarFloat(field.dataType) || field.dataType.IsEmpty())) {
                continue;
            }
            if (TfStringToLower(field.name.GetString()) == name) {
                return field.name;
            }
        }
    }

    return TfToken();
}

const SdfPath&
getMaterialPath()
{
    static const SdfPath path = getScopePath().AppendChild(TfToken("volumeSmoke"));

    return path;
}

const SdfPath&
getEmissionMaterialPath()
{
    static const SdfPath path = getScopePath().AppendChild(TfToken("volumeFire"));

    return path;
}

const SdfPath&
getFireOnlyMaterialPath()
{
    static const SdfPath path = getScopePath().AppendChild(TfToken("volumeFireOnly"));

    return path;
}

const TfToken&
getFieldAlias()
{
    static const TfToken alias("natronDefaultField");

    return alias;
}

const TfToken&
getEmissionFieldAlias()
{
    static const TfToken alias("natronDefaultEmission");

    return alias;
}

void
registerForStorm()
{
    static std::once_flag once;
    std::call_once(once, []() {
        HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
            kStormDisplayName,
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
    const TfToken& shaderId = getShaderId();
    if (shaderId.IsEmpty()) {
        return input;
    }

    return DefaultMaterialFilter::New(input, shaderId);
}
} // namespace StormVolumeDefaultMaterial

NATRON_NAMESPACE_EXIT
