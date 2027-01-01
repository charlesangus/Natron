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

#include "UtilityVolume.h"

#include <algorithm>
#include <vector>

#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/instancer.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/volumeFieldSchema.h>
#include <pxr/usd/sdf/assetPath.h>

#include "Engine/Nodes/Scene/FogBoxPrimvars.h"
#include "Engine/Nodes/Scene/Utility/UtilityInstancer.h"
#include "Engine/Nodes/Scene/Utility/UtilityPrimvars.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
template <typename T>
T
fogValue(const VtValue& value,
         T fallback)
{
    return value.IsHolding<T>() ? value.UncheckedGet<T>() : fallback;
}

// A volume carrying the fog density primvar is a fog box; its other fog primvars fall back to
// the node's defaults when absent.
UtilityScene::VolumeFog
readFog(HdSceneDelegate* sceneDelegate,
        const SdfPath& id)
{
    UtilityScene::VolumeFog fog;
    const UtilityScene::VolumeFog defaults;

    for (const HdPrimvarDescriptor& pv : sceneDelegate->GetPrimvarDescriptors(id, HdInterpolationConstant)) {
        const std::string& name = pv.name.GetString();

        if (name == kFogBoxPrimvarDensity) {
            fog.present = true;
            fog.density = std::max(0.f, fogValue(sceneDelegate->Get(id, pv.name), defaults.density));
        } else if (name == kFogBoxPrimvarNoiseAmplitude) {
            fog.noiseAmplitude = std::max(0.f, fogValue(sceneDelegate->Get(id, pv.name), defaults.noiseAmplitude));
        } else if (name == kFogBoxPrimvarNoiseFrequency) {
            fog.noiseFrequency = fogValue(sceneDelegate->Get(id, pv.name), defaults.noiseFrequency);
        } else if (name == kFogBoxPrimvarNoiseOctaves) {
            fog.noiseOctaves = std::min(kFogBoxMaxNoiseOctaves, std::max(kFogBoxMinNoiseOctaves, fogValue(sceneDelegate->Get(id, pv.name), defaults.noiseOctaves)));
        } else if (name == kFogBoxPrimvarNoiseOffset) {
            fog.noiseOffset = fogValue(sceneDelegate->Get(id, pv.name), defaults.noiseOffset);
        } else if (name == kFogBoxPrimvarStepSize) {
            fog.stepSize = std::max(0.f, fogValue(sceneDelegate->Get(id, pv.name), defaults.stepSize));
        }
    }
    if (!fog.present) {
        return defaults;
    }

    return fog;
}
} // anonymous namespace

UtilityVolume::UtilityVolume(const SdfPath& id)
    : HdVolume(id)
{
}

UtilityVolume::~UtilityVolume()
{
}

HdDirtyBits
UtilityVolume::GetInitialDirtyBitsMask() const
{
    return HdChangeTracker::Clean
        | HdChangeTracker::InitRepr
        | HdChangeTracker::DirtyPrimID
        | HdChangeTracker::DirtyExtent
        | HdChangeTracker::DirtyTransform
        | HdChangeTracker::DirtyVisibility
        | HdChangeTracker::DirtyPrimvar
        | HdChangeTracker::DirtyInstancer
        | HdChangeTracker::DirtyInstanceIndex
        | HdChangeTracker::DirtyMaterialId
        | HdChangeTracker::DirtyCategories
        | HdChangeTracker::DirtyVolumeField;
}

HdDirtyBits
UtilityVolume::_PropagateDirtyBits(HdDirtyBits bits) const
{
    return bits;
}

void
UtilityVolume::_InitRepr(const TfToken& reprToken,
                         HdDirtyBits* /*dirtyBits*/)
{
    if (std::find_if(_reprs.begin(), _reprs.end(), _ReprComparator(reprToken)) == _reprs.end()) {
        _reprs.emplace_back(reprToken, HdReprSharedPtr());
    }
}

// Hydra updates a dirty tag even for a prim it will not sync, and that is the only call a prim whose
// purpose moved out of the tracked tags gets.
void
UtilityVolume::UpdateRenderTag(HdSceneDelegate* delegate,
                               HdRenderParam* renderParam)
{
    HdVolume::UpdateRenderTag(delegate, renderParam);
    if (_volume) {
        static_cast<UtilityRenderParam*>(renderParam)->scene()->setVolumeRenderTag(_volume, GetRenderTag());
    }
}

void
UtilityVolume::Sync(HdSceneDelegate* sceneDelegate,
                    HdRenderParam* renderParam,
                    HdDirtyBits* dirtyBits,
                    const TfToken& /*reprToken*/)
{
    const SdfPath& id = GetId();
    const HdDirtyBits bits = *dirtyBits;
    UtilityScene* scene = static_cast<UtilityRenderParam*>(renderParam)->scene();
    const bool fresh = !_volume;

    if (fresh) {
        _volume = scene->addVolume(id, GetPrimId(), utilityAssetPath(sceneDelegate, id));
    } else {
        scene->setVolumePrimId(_volume, GetPrimId());
    }
    scene->countPrimSync();
    scene->setVolumeRenderTag(_volume, GetRenderTag());
    _UpdateVisibility(sceneDelegate, dirtyBits);
    if (!IsVisible()) {
        scene->setVolumeInstances(_volume, std::vector<GfMatrix4d>());
        // Hydra skips an invisible prim until its visibility is dirtied again, then hands back what is left
        // here, so a hidden volume costs nothing while it stays hidden.
        *dirtyBits &= ~(HdChangeTracker::DirtyVisibility | HdChangeTracker::NewRepr);

        return;
    }
    if (bits & HdChangeTracker::DirtyMaterialId) {
        SetMaterialId(sceneDelegate->GetMaterialId(id));
        scene->setVolumeMaterialId(_volume, GetMaterialId());
    }
    if (bits & HdChangeTracker::DirtyVolumeField) {
        std::vector<UtilityScene::VolumeField> fields;

        for (const HdVolumeFieldDescriptor& descriptor : sceneDelegate->GetVolumeFieldDescriptors(id)) {
            UtilityScene::VolumeField field;

            field.name = descriptor.fieldName;
            field.fieldId = descriptor.fieldId;
            field.fieldPrimType = descriptor.fieldPrimType;
            fields.push_back(field);
        }
        std::sort(fields.begin(), fields.end(), [](const UtilityScene::VolumeField& a, const UtilityScene::VolumeField& b) {
            return a.name < b.name;
        });
        scene->setVolumeFields(_volume, fields);
    }
    if (HdChangeTracker::IsAnyPrimvarDirty(bits, id)) {
        scene->setVolumeFog(_volume, readFog(sceneDelegate, id));
    }
    if (HdChangeTracker::IsExtentDirty(bits, id)) {
        scene->setVolumeExtent(_volume, sceneDelegate->GetExtent(id));
    }
    if (HdChangeTracker::IsTransformDirty(bits, id)) {
        _transform = sceneDelegate->GetTransform(id);
    }
    if (HdChangeTracker::IsVisibilityDirty(bits, id) || HdChangeTracker::IsTransformDirty(bits, id)
        || HdChangeTracker::IsInstancerDirty(bits, id) || HdChangeTracker::IsInstanceIndexDirty(bits, id)
        || (bits & HdChangeTracker::DirtyCategories)) {
        _UpdateInstancer(sceneDelegate, dirtyBits);
        syncInstances(sceneDelegate, scene);
    }
    if ((bits & HdChangeTracker::DirtyCategories) || HdChangeTracker::IsInstancerDirty(bits, id)) {
        scene->setVolumeCategories(_volume, utilityPrimCategories(sceneDelegate, id, GetInstancerId()));
    }
    *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
}

void
UtilityVolume::syncInstances(HdSceneDelegate* sceneDelegate,
                             UtilityScene* scene)
{
    const SdfPath& id = GetId();
    const SdfPath& instancerId = GetInstancerId();
    std::vector<GfMatrix4d> transforms;
    std::vector<TfTokenVector> categories;

    if (instancerId.IsEmpty()) {
        transforms.push_back(_transform);
    } else {
        HdRenderIndex& renderIndex = sceneDelegate->GetRenderIndex();

        HdInstancer::_SyncInstancerAndParents(renderIndex, instancerId);

        UtilityInstancer* instancer = static_cast<UtilityInstancer*>(renderIndex.GetInstancer(instancerId));

        if (TF_VERIFY(instancer)) {
            const VtMatrix4dArray instances = instancer->computeInstanceTransforms(id);

            transforms.reserve(instances.size());
            for (const GfMatrix4d& instance : instances) {
                transforms.push_back(_transform * instance);
            }
            categories = instancer->computeInstanceCategories(id);
            if (categories.size() != transforms.size()) {
                categories.clear();
            }
        }
    }
    scene->setVolumeInstances(_volume, transforms, categories);
}

void
UtilityVolume::Finalize(HdRenderParam* renderParam)
{
    if (_volume) {
        static_cast<UtilityRenderParam*>(renderParam)->scene()->removeVolume(_volume);
        _volume = 0;
    }
}

UtilityField::UtilityField(const TfToken& primType,
                           const SdfPath& id)
    : HdField(id)
    , _primType(primType)
{
}

UtilityField::~UtilityField()
{
}

HdDirtyBits
UtilityField::GetInitialDirtyBitsMask() const
{
    return HdField::AllDirty;
}

void
UtilityField::Sync(HdSceneDelegate* sceneDelegate,
                   HdRenderParam* renderParam,
                   HdDirtyBits* dirtyBits)
{
    if (*dirtyBits & HdField::DirtyParams) {
        const SdfPath& id = GetId();
        UtilityScene::Field field;

        field.path = id;
        field.primType = _primType;

        const VtValue filePath = sceneDelegate->Get(id, HdFieldTokens->filePath);

        if (filePath.IsHolding<SdfAssetPath>()) {
            const SdfAssetPath& asset = filePath.UncheckedGet<SdfAssetPath>();

            field.filePath = asset.GetResolvedPath().empty() ? asset.GetAssetPath() : asset.GetResolvedPath();
        }

        const VtValue fieldName = sceneDelegate->Get(id, HdFieldTokens->fieldName);

        if (fieldName.IsHolding<TfToken>()) {
            field.fieldName = fieldName.UncheckedGet<TfToken>();
        }

        const VtValue fieldIndex = sceneDelegate->Get(id, HdVolumeFieldSchemaTokens->fieldIndex);

        if (fieldIndex.IsHolding<int>()) {
            field.fieldIndex = fieldIndex.UncheckedGet<int>();
        }

        const VtValue fieldDataType = sceneDelegate->Get(id, HdVolumeFieldSchemaTokens->fieldDataType);

        if (fieldDataType.IsHolding<TfToken>()) {
            field.fieldDataType = fieldDataType.UncheckedGet<TfToken>();
        }
        static_cast<UtilityRenderParam*>(renderParam)->scene()->setField(field);
        _synced = true;
    }
    *dirtyBits = HdField::Clean;
}

void
UtilityField::Finalize(HdRenderParam* renderParam)
{
    if (_synced) {
        static_cast<UtilityRenderParam*>(renderParam)->scene()->removeField(GetId());
        _synced = false;
    }
}

NATRON_NAMESPACE_EXIT
