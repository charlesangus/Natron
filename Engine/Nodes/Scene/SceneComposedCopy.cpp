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

#include "SceneComposedCopy.h"

#include <algorithm>
#include <set>
#include <string>

#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/usd/primTypeInfo.h>
#include <pxr/usd/usd/tokens.h>

NATRON_NAMESPACE_ENTER

namespace {
const char* const kNatronCustomDataPrefix = "natron:";
// How many steps of a walk run between two polls of an abort callback.
const unsigned kAbortPollInterval = 256;

bool
startsWith(const std::string& s,
           const std::string& prefix)
{
    return s.compare(0, prefix.size(), prefix) == 0;
}

// Fields the copy authors itself, and the composition arcs, instancing and variant fields whose
// effect the composed copy has already resolved.
bool
isCopiedSeparately(const PXR_NS::TfToken& key)
{
    static const std::set<std::string> fields = {
        "apiSchemas",
        "bindMaterialAs",
        "connectionPaths",
        "custom",
        "default",
        "inheritPaths",
        "instanceable",
        "payload",
        "primChildren",
        "properties",
        "references",
        "relocates",
        "specializes",
        "specifier",
        "spline",
        "targetPaths",
        "timeSamples",
        "typeName",
        "variability",
        "variantChildren",
        "variantSelection",
        "variantSetNames",
    };

    return fields.count(key.GetString()) != 0;

    PXR_NS::SdfAssetPath
    anchorAsset(const PXR_NS::SdfAssetPath& asset,
                const PXR_NS::SdfLayerHandle& anchor)
    {
        const std::string& path = asset.GetAssetPath();

        if (path.empty()) {
            return asset;
        }
        const std::string anchored = PXR_NS::SdfComputeAssetPathRelativeToLayer(anchor, path);

        return (anchored.empty() || (anchored == path)) ? asset : PXR_NS::SdfAssetPath(anchored);
    }

} // anonymous namespace

namespace ComposedCopy {
    bool
    AbortPoll::operator()()
    {
        if (!_hit && _aborted && ((++_count % kAbortPollInterval) == 0)) {
            _hit = _aborted();
        }

        return _hit;
    }

    PXR_NS::VtValue
    anchorAssets(const PXR_NS::VtValue& value,
                 const PXR_NS::SdfLayerHandle& anchor)
    {
        if (!anchor) {
            return value;
        }
        if (value.IsHolding<PXR_NS::SdfAssetPath>()) {
            return PXR_NS::VtValue(anchorAsset(value.UncheckedGet<PXR_NS::SdfAssetPath>(), anchor));
        }
        if (value.IsHolding<PXR_NS::VtArray<PXR_NS::SdfAssetPath>>()) {
            PXR_NS::VtArray<PXR_NS::SdfAssetPath> assets = value.UncheckedGet<PXR_NS::VtArray<PXR_NS::SdfAssetPath>>();
            for (PXR_NS::SdfAssetPath& asset : assets) {
                asset = anchorAsset(asset, anchor);
            }

            return PXR_NS::VtValue(assets);
        }

        return value;
    }

    PXR_NS::SdfPath
    Copier::remap(const PXR_NS::SdfPath& path) const
    {
        const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>* best = nullptr;

        for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& move : _moves) {
            if (path.HasPrefix(move.first) && (!best || (move.first.GetPathElementCount() > best->first.GetPathElementCount()))) {
                best = &move;
            }
        }

        return best ? path.ReplacePrefix(best->first, best->second) : path;
    }

    PXR_NS::SdfPathVector
    Copier::remap(const PXR_NS::SdfPathVector& paths) const
    {
        PXR_NS::SdfPathVector remapped;

        remapped.reserve(paths.size());
        for (const PXR_NS::SdfPath& path : paths) {
            remapped.push_back(remap(path));
        }

        return remapped;
    }

    PXR_NS::VtValue
    Copier::remapExpression(const PXR_NS::VtValue& value) const
    {
        if (_moves.empty() || !value.IsHolding<PXR_NS::SdfPathExpression>()) {
            return value;
        }
        PXR_NS::SdfPathExpression expression = value.UncheckedGet<PXR_NS::SdfPathExpression>();
        for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& move : _moves) {
            expression = std::move(expression).ReplacePrefix(move.first, move.second);
        }

        return PXR_NS::VtValue(expression);
    }

    void
    Copier::addApiSchemas(const PXR_NS::SdfPrimSpecHandle& spec,
                          const PXR_NS::TfTokenVector& schemas)
    {
        if (schemas.empty()) {
            return;
        }
        PXR_NS::SdfTokenListOp listOp;
        const PXR_NS::VtValue current = spec->GetInfo(PXR_NS::UsdTokens->apiSchemas);
        if (current.IsHolding<PXR_NS::SdfTokenListOp>()) {
            listOp = current.UncheckedGet<PXR_NS::SdfTokenListOp>();
        }
        PXR_NS::TfTokenVector prepended = listOp.GetPrependedItems();
        bool changed = false;
        for (const PXR_NS::TfToken& schema : schemas) {
            if (std::find(prepended.begin(), prepended.end(), schema) == prepended.end()) {
                prepended.push_back(schema);
                changed = true;
            }
        }
        if (changed) {
            listOp.SetPrependedItems(prepended);
            spec->SetInfo(PXR_NS::UsdTokens->apiSchemas, PXR_NS::VtValue(listOp));
        }
    }

    void
    Copier::copyMetadata(const PXR_NS::UsdObject& object,
                         const PXR_NS::SdfSpecHandle& spec) const
    {
        for (const auto& entry : object.GetAllAuthoredMetadata()) {
            const PXR_NS::TfToken& key = entry.first;
            if (isCopiedSeparately(key) || !spec->GetSchema().IsValidFieldForSpec(key, spec->GetSpecType())) {
                continue;
            }
            PXR_NS::VtValue value = entry.second;
            if ((key == PXR_NS::SdfFieldKeys->CustomData) && value.IsHolding<PXR_NS::VtDictionary>()) {
                PXR_NS::VtDictionary customData = value.UncheckedGet<PXR_NS::VtDictionary>();
                for (PXR_NS::VtDictionary::iterator it = customData.begin(); it != customData.end();) {
                    if (startsWith(it->first, kNatronCustomDataPrefix)) {
                        it = customData.erase(it);
                    } else {
                        ++it;
                    }
                }
                if (customData.empty()) {
                    continue;
                }
                value = PXR_NS::VtValue(customData);
            }
            spec->SetInfo(key, value);
        }
    }

    bool
    Copier::copyProperty(const PXR_NS::UsdProperty& property,
                         const PXR_NS::SdfPrimSpecHandle& primSpec)
    {
        if (_layer->GetPropertyAtPath(primSpec->GetPath().AppendProperty(property.GetName()))) {
            return true;
        }
        if (property.Is<PXR_NS::UsdAttribute>()) {
            return copyAttribute(property.As<PXR_NS::UsdAttribute>(), primSpec);
        }
        if (property.Is<PXR_NS::UsdRelationship>()) {
            return copyRelationship(property.As<PXR_NS::UsdRelationship>(), primSpec);
        }

        return true;
    }

    bool
    Copier::copyAttribute(const PXR_NS::UsdAttribute& attribute,
                          const PXR_NS::SdfPrimSpecHandle& primSpec)
    {
        const PXR_NS::SdfValueTypeName typeName = attribute.GetTypeName();

        if (!typeName) {
            return true;
        }
        const PXR_NS::SdfAttributeSpecHandle spec = PXR_NS::SdfAttributeSpec::New(primSpec, attribute.GetName().GetString(), typeName, attribute.GetVariability(), attribute.IsCustom());
        if (!spec) {
            _failedPath = primSpec->GetPath().AppendProperty(attribute.GetName());

            return false;
        }
        copyMetadata(attribute, spec);

        // Relative asset paths resolve against the layer whose opinion wins, which the copy is not.
        PXR_NS::SdfLayerHandle defaultAnchor;
        PXR_NS::SdfLayerHandle samplesAnchor;
        bool hasDefault = false;
        for (const PXR_NS::SdfPropertySpecHandle& opinion : attribute.GetPropertyStack()) {
            if (!hasDefault && opinion->HasDefaultValue()) {
                hasDefault = true;
                defaultAnchor = opinion->GetLayer();
            }
            if (!samplesAnchor && (opinion->GetLayer()->GetNumTimeSamplesForPath(opinion->GetPath()) > 0)) {
                samplesAnchor = opinion->GetLayer();
            }
        }
        if (hasDefault) {
            PXR_NS::VtValue value;
            spec->SetDefaultValue(attribute.Get(&value, PXR_NS::UsdTimeCode::Default()) ? remapExpression(anchorAssets(value, defaultAnchor)) : PXR_NS::VtValue(PXR_NS::SdfValueBlock()));
        }
        std::vector<double> times;
        if (attribute.GetTimeSamples(&times)) {
            for (double time : times) {
                PXR_NS::VtValue value;
                _layer->SetTimeSample(spec->GetPath(), time, attribute.Get(&value, PXR_NS::UsdTimeCode(time)) ? anchorAssets(value, samplesAnchor) : PXR_NS::VtValue(PXR_NS::SdfValueBlock()));
            }
        }
        if (attribute.HasAuthoredConnections()) {
            PXR_NS::SdfPathVector sources;
            attribute.GetConnections(&sources);
            // connectionPaths is a read-only field for SetInfo; only the list editor writes it.
            spec->GetConnectionPathList().ClearEditsAndMakeExplicit();
            spec->GetConnectionPathList().GetExplicitItems() = remap(sources);
        }

        return true;
    } // Copier::copyAttribute

    bool
    Copier::copyRelationship(const PXR_NS::UsdRelationship& relationship,
                             const PXR_NS::SdfPrimSpecHandle& primSpec)
    {
        const PXR_NS::SdfRelationshipSpecHandle spec = PXR_NS::SdfRelationshipSpec::New(primSpec, relationship.GetName().GetString(), relationship.IsCustom());

        if (!spec) {
            _failedPath = primSpec->GetPath().AppendProperty(relationship.GetName());

            return false;
        }
        copyMetadata(relationship, spec);
        if (relationship.HasAuthoredMetadata(PXR_NS::UsdShadeTokens->bindMaterialAs)) {
            spec->SetInfo(PXR_NS::UsdShadeTokens->bindMaterialAs, PXR_NS::VtValue(PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(relationship)));
        }
        if (relationship.HasAuthoredTargets()) {
            PXR_NS::SdfPathVector targets;
            relationship.GetTargets(&targets);
            // targetPaths is a read-only field for SetInfo; only the list editor writes it.
            spec->GetTargetPathList().ClearEditsAndMakeExplicit();
            spec->GetTargetPathList().GetExplicitItems() = remap(targets);
        }

        return true;
    }

    bool
    Copier::copyPrim(const PXR_NS::UsdPrim& prim,
                     const PXR_NS::SdfPath& path)
    {
        const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(_layer, path);

        if (!spec) {
            _failedPath = path;

            return false;
        }
        spec->SetSpecifier(PXR_NS::SdfSpecifierDef);
        if (!prim.GetTypeName().IsEmpty()) {
            spec->SetTypeName(prim.GetTypeName().GetString());
        }
        addApiSchemas(spec, prim.GetPrimTypeInfo().GetAppliedAPISchemas());
        copyMetadata(prim, spec);
        for (const PXR_NS::UsdProperty& property : prim.GetAuthoredProperties()) {
            if (!copyProperty(property, spec)) {
                return false;
            }
        }

        return true;
    }
} // namespace ComposedCopy

NATRON_NAMESPACE_EXIT
