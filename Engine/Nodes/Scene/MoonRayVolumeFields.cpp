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
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <pxr/base/gf/vec3f.h>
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
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/volumeFieldBindingSchema.h>
#include <pxr/imaging/hd/volumeFieldSchema.h>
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
            const SdfPath material = boundMaterial(prim.dataSource);
            std::set<SdfPath> inputs;
            for (const std::pair<const TfToken, SdfPath>& field : fieldPaths) {
                inputs.insert(field.second);
            }
            if (!material.IsEmpty()) {
                inputs.insert(material);
            }
            noteVolume(path, inputs);
            const DelegateSupport::FieldPlan plan = DelegateSupport::planFields(fields, DelegateSupport::VolumeLimits::moonRay());
            for (const TfToken& name : plan.leftOut) {
                fieldPaths.erase(name);
            }
            if (!plan.density.IsEmpty()) {
                fieldPaths[kDensity] = fieldPaths[plan.density];
            }
            const bool unusable = !material.IsEmpty() && lacksVolumeShader(_GetInputSceneIndex()->GetPrim(material));
            const bool bindEmission = fieldPaths.count(kEmission) && (material.IsEmpty() || unusable);
            const bool unbind = unusable && !bindEmission;
            if (plan.leftOut.empty() && plan.density.IsEmpty() && !bindEmission && !unbind) {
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
            } else if (unbind) {
                editor.Set(HdMaterialBindingsSchema::GetDefaultLocator(), HdRetainedContainerDataSource::New());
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
                HdSceneIndexObserver::AddedPrimEntries added(entries);
                added.emplace_back(getScopePath(), TfToken());
                added.emplace_back(getEmissionMaterialPath(), HdPrimTypeTokens->material);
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
                    for (std::map<SdfPath, std::set<SdfPath>>::iterator it = _volumeInputs.lower_bound(entry.primPath); (it != _volumeInputs.end()) && it->first.HasPrefix(entry.primPath);) {
                        for (const SdfPath& input : it->second) {
                            forgetUser(input, it->first);
                        }
                        it = _volumeInputs.erase(it);
                    }
                }
                for (const HdSceneIndexObserver::RemovedPrimEntry& entry : entries) {
                    for (std::map<SdfPath, std::set<SdfPath>>::const_iterator it = _inputUsers.lower_bound(entry.primPath); (it != _inputUsers.end()) && it->first.HasPrefix(entry.primPath); ++it) {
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
            {
                std::lock_guard<std::mutex> lock(_mutex);
                if (_inputUsers.empty()) {
                    return;
                }
                for (const HdSceneIndexObserver::DirtiedPrimEntry& entry : entries) {
                    if (entry.dirtyLocators.Intersects(kInputs)) {
                        dirtyUsersOf(entry.primPath, &dirtied);
                    }
                }
            }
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
            for (const SdfPath& volume : users->second) {
                dirtied->emplace_back(volume, HdDataSourceLocatorSet { HdMaterialBindingsSchema::GetDefaultLocator(), HdVolumeFieldBindingSchema::GetDefaultLocator() });
            }
        }

        const HdContainerDataSourceHandle _emissionMaterial;
        mutable std::mutex _mutex;
        bool _announced = false;
        // Ordered, so that everything below a removed prim is one range.
        mutable std::map<SdfPath, std::set<SdfPath>> _volumeInputs;
        mutable std::map<SdfPath, std::set<SdfPath>> _inputUsers;
    };
} // anonymous namespace

const SdfPath&
getEmissionMaterialPath()
{
    static const SdfPath path = getScopePath().AppendChild(TfToken("volumeEmission"));

    return path;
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
