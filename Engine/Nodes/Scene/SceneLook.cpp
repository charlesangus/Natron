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

#include "SceneLook.h"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <utility>

#include <QStringList>

#include "Engine/EffectInstance.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"

#include <pxr/usd/sdf/copyUtils.h>
#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/sdf/pathExpression.h>
#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/primTypeInfo.h>
#include <pxr/usd/usd/tokens.h>

NATRON_NAMESPACE_ENTER

namespace {
const char* const kMaterialBindingAPI = "MaterialBindingAPI";
const char* const kCollectionAPIPrefix = "CollectionAPI:";
const char* const kNatronCustomDataPrefix = "natron:";
const char* const kMembershipExpression = "membershipExpression";
// How many steps of a walk run between two polls of an abort callback.
const unsigned kAbortPollInterval = 256;

// Calls aborted every kAbortPollInterval polls, and stays true once it returned true.
class AbortPoll {
public:
    explicit AbortPoll(const std::function<bool()>& aborted)
        : _aborted(aborted)
    {
    }

    bool operator()()
    {
        if (!_hit && _aborted && ((++_count % kAbortPollInterval) == 0)) {
            _hit = _aborted();
        }

        return _hit;
    }

private:
    const std::function<bool()>& _aborted;
    unsigned _count = 0;
    bool _hit = false;
};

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
}

bool
isBindingName(const PXR_NS::TfToken& name)
{
    const std::string& binding = PXR_NS::UsdShadeTokens->materialBinding.GetString();

    return (name.GetString() == binding) || startsWith(name.GetString(), binding + ":");
}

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

class LookBaker {
public:
    LookBaker(const PXR_NS::UsdStageRefPtr& stage,
              const LookBakeOptions& options,
              const PXR_NS::SdfLayerHandle& look,
              LookReport* report,
              std::string* errorMessage)
        : _stage(stage)
        , _options(options)
        , _look(look)
        , _report(report)
        , _error(errorMessage)
        , _poll(_options.aborted)
    {
    }

    bool bake();

private:
    bool fail(const QString& message)
    {
        *_error = message.toStdString();

        return false;
    }

    bool failAt(const PXR_NS::SdfPath& path)
    {
        return fail(EffectInstance::tr("USD could not author %1 in the look.").arg(QString::fromStdString(path.GetString())));
    }

    bool cancelled()
    {
        if (!_poll()) {
            return false;
        }
        fail(EffectInstance::tr("The bake was cancelled."));

        return true;
    }

    PXR_NS::SdfPath remap(const PXR_NS::SdfPath& path) const;
    PXR_NS::SdfPathVector remap(const PXR_NS::SdfPathVector& paths) const;
    PXR_NS::VtValue remapExpression(const PXR_NS::VtValue& value) const;
    bool gather(const PXR_NS::UsdPrim& rootPrim);
    void placeOutsideMaterials();
    PXR_NS::SdfPrimSpecHandle overAt(const PXR_NS::SdfPath& path);
    void addApiSchemas(const PXR_NS::SdfPrimSpecHandle& spec, const PXR_NS::TfTokenVector& schemas);
    void copyMetadata(const PXR_NS::UsdObject& object, const PXR_NS::SdfSpecHandle& spec);
    bool copyProperty(const PXR_NS::UsdProperty& property, const PXR_NS::SdfPrimSpecHandle& primSpec);
    bool copyAttribute(const PXR_NS::UsdAttribute& attribute, const PXR_NS::SdfPrimSpecHandle& primSpec);
    bool copyRelationship(const PXR_NS::UsdRelationship& relationship, const PXR_NS::SdfPrimSpecHandle& primSpec);
    bool copyMaterial(const PXR_NS::SdfPath& source);
    bool defineOutsideAncestors(const PXR_NS::SdfPath& path);
    bool defineMaterialsScope();
    bool copyBindings();
    bool copyCollections();

    PXR_NS::UsdStageRefPtr _stage;
    LookBakeOptions _options;
    PXR_NS::SdfLayerHandle _look;
    LookReport* _report;
    std::string* _error;
    AbortPoll _poll;

    std::vector<PXR_NS::SdfPath> _rootMaterials;
    std::set<PXR_NS::SdfPath> _boundMaterials;
    std::vector<PXR_NS::UsdRelationship> _bindings;
    std::vector<PXR_NS::SdfPath> _pendingCollections;
    // Top-level material subtrees to copy, sorted so that renaming on collisions is stable.
    std::set<PXR_NS::SdfPath> _sources;
    std::vector<PXR_NS::SdfPath> _outsideSources;
    std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>> _moves;
    PXR_NS::SdfPath _scopePath;
};

PXR_NS::SdfPath
LookBaker::remap(const PXR_NS::SdfPath& path) const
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
LookBaker::remap(const PXR_NS::SdfPathVector& paths) const
{
    PXR_NS::SdfPathVector remapped;

    remapped.reserve(paths.size());
    for (const PXR_NS::SdfPath& path : paths) {
        remapped.push_back(remap(path));
    }

    return remapped;
}

PXR_NS::VtValue
LookBaker::remapExpression(const PXR_NS::VtValue& value) const
{
    if (_moves.empty() || !value.IsHolding<PXR_NS::SdfPathExpression>()) {
        return value;
    }
    PXR_NS::SdfPathExpression expression = value.UncheckedGet<PXR_NS::SdfPathExpression>();
    // Each source lies outside the root and its destination under it, so no replacement undoes another.
    for (const std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>& move : _moves) {
        expression = std::move(expression).ReplacePrefix(move.first, move.second);
    }

    return PXR_NS::VtValue(expression);
}

bool
LookBaker::gather(const PXR_NS::UsdPrim& rootPrim)
{
    // Not UsdPrimIsLoaded: an unloaded payload is reported, not silently left out.
    const PXR_NS::UsdPrimRange range(rootPrim, PXR_NS::UsdTraverseInstanceProxies(PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract));

    for (PXR_NS::UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
        const PXR_NS::UsdPrim& prim = *it;
        if (cancelled()) {
            return false;
        }
        if (prim.IsPseudoRoot()) {
            continue;
        }
        if (!prim.IsLoaded()) {
            _report->unloadedPayloads.push_back(prim.GetPath());
            it.PruneChildren();
        }
        if (prim.IsA<PXR_NS::UsdShadeMaterial>()) {
            _rootMaterials.push_back(prim.GetPath());
            it.PruneChildren();
            continue;
        }
        for (const PXR_NS::UsdProperty& property : prim.GetAuthoredProperties(isBindingName)) {
            if (!property.Is<PXR_NS::UsdRelationship>()) {
                continue;
            }
            const PXR_NS::UsdRelationship rel = property.As<PXR_NS::UsdRelationship>();
            _bindings.push_back(rel);
            if (prim.IsInstanceProxy()) {
                _report->instanceProxyBindings.push_back(rel.GetPath());
            }
            PXR_NS::SdfPath materialPath;
            if (PXR_NS::UsdShadeMaterialBindingAPI::CollectionBinding::IsCollectionBindingRel(rel)) {
                const PXR_NS::UsdShadeMaterialBindingAPI::CollectionBinding binding(rel);
                materialPath = binding.GetMaterialPath();
                if (!binding.GetCollectionPath().IsEmpty()) {
                    _pendingCollections.push_back(binding.GetCollectionPath());
                }
            } else {
                materialPath = PXR_NS::UsdShadeMaterialBindingAPI::DirectBinding(rel).GetMaterialPath();
            }
            PXR_NS::SdfPathVector targets;
            rel.GetTargets(&targets);
            // An explicitly empty binding unbinds; it names no material on purpose.
            if (targets.empty()) {
                continue;
            }
            const PXR_NS::UsdPrim material = materialPath.IsEmpty() ? PXR_NS::UsdPrim() : _stage->GetPrimAtPath(materialPath);
            if (!material || !material.IsA<PXR_NS::UsdShadeMaterial>()) {
                _report->unresolvedMaterials.push_back(LookUnresolvedMaterial { rel.GetPath(), materialPath });
            } else {
                _boundMaterials.insert(materialPath);
            }
        }
    }

    for (const PXR_NS::SdfPath& material : _rootMaterials) {
        const bool bound = std::any_of(_boundMaterials.begin(), _boundMaterials.end(), [&material](const PXR_NS::SdfPath& path) {
            return path.HasPrefix(material);
        });
        if (_options.includeUnboundMaterials || bound) {
            _sources.insert(material);
        }
    }
    // A bound material nested in another bound material is copied with it.
    for (const PXR_NS::SdfPath& material : _boundMaterials) {
        const bool nested = std::any_of(_boundMaterials.begin(), _boundMaterials.end(), [&material](const PXR_NS::SdfPath& other) {
            return (other != material) && material.HasPrefix(other);
        });
        if (!material.HasPrefix(_options.root) && !nested) {
            _outsideSources.push_back(material);
        }
    }

    return true;
} // LookBaker::gather

void
LookBaker::placeOutsideMaterials()
{
    if ((_options.materialsLocation != eLookMaterialsLocationUnderRoot) || _outsideSources.empty()) {
        return;
    }
    _scopePath = _options.root.AppendChild(PXR_NS::TfToken(_options.materialsScope));
    std::map<PXR_NS::SdfPath, PXR_NS::SdfPath> takenBy;
    for (const PXR_NS::SdfPath& source : _outsideSources) {
        const std::string& leaf = source.GetName();
        PXR_NS::SdfPath candidate = _scopePath.AppendChild(source.GetNameToken());
        PXR_NS::SdfPath firstOccupant;
        for (int n = 1;; ++n) {
            PXR_NS::SdfPath occupant;
            const std::map<PXR_NS::SdfPath, PXR_NS::SdfPath>::const_iterator taken = takenBy.find(candidate);
            if (taken != takenBy.end()) {
                occupant = taken->second;
            } else if (_stage->GetPrimAtPath(candidate)) {
                occupant = candidate;
            } else {
                break;
            }
            if (firstOccupant.IsEmpty()) {
                firstOccupant = occupant;
            }
            candidate = _scopePath.AppendChild(PXR_NS::TfToken(leaf + "_" + std::to_string(n)));
        }
        if (!firstOccupant.IsEmpty()) {
            _report->collisions.push_back(LookCollision { firstOccupant, source, candidate });
        }
        takenBy[candidate] = source;
        _moves.emplace_back(source, candidate);
        _report->movedMaterials.push_back(LookMovedMaterial { source, candidate });
    }
}

PXR_NS::SdfPrimSpecHandle
LookBaker::overAt(const PXR_NS::SdfPath& path)
{
    return PXR_NS::SdfCreatePrimInLayer(_look, path);
}

void
LookBaker::addApiSchemas(const PXR_NS::SdfPrimSpecHandle& spec,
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
LookBaker::copyMetadata(const PXR_NS::UsdObject& object,
                        const PXR_NS::SdfSpecHandle& spec)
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
LookBaker::copyProperty(const PXR_NS::UsdProperty& property,
                        const PXR_NS::SdfPrimSpecHandle& primSpec)
{
    if (_look->GetPropertyAtPath(primSpec->GetPath().AppendProperty(property.GetName()))) {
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
LookBaker::copyAttribute(const PXR_NS::UsdAttribute& attribute,
                         const PXR_NS::SdfPrimSpecHandle& primSpec)
{
    const PXR_NS::SdfValueTypeName typeName = attribute.GetTypeName();

    if (!typeName) {
        return true;
    }
    const PXR_NS::SdfAttributeSpecHandle spec = PXR_NS::SdfAttributeSpec::New(primSpec, attribute.GetName().GetString(), typeName, attribute.GetVariability(), attribute.IsCustom());
    if (!spec) {
        return failAt(primSpec->GetPath().AppendProperty(attribute.GetName()));
    }
    copyMetadata(attribute, spec);

    // Relative asset paths resolve against the layer whose opinion wins, which the look is not.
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
            _look->SetTimeSample(spec->GetPath(), time, attribute.Get(&value, PXR_NS::UsdTimeCode(time)) ? anchorAssets(value, samplesAnchor) : PXR_NS::VtValue(PXR_NS::SdfValueBlock()));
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
} // LookBaker::copyAttribute

bool
LookBaker::copyRelationship(const PXR_NS::UsdRelationship& relationship,
                            const PXR_NS::SdfPrimSpecHandle& primSpec)
{
    const PXR_NS::SdfRelationshipSpecHandle spec = PXR_NS::SdfRelationshipSpec::New(primSpec, relationship.GetName().GetString(), relationship.IsCustom());

    if (!spec) {
        return failAt(primSpec->GetPath().AppendProperty(relationship.GetName()));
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
LookBaker::copyMaterial(const PXR_NS::SdfPath& source)
{
    const PXR_NS::UsdPrim material = _stage->GetPrimAtPath(source);

    if (!material) {
        return true;
    }
    for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(material, PXR_NS::UsdTraverseInstanceProxies())) {
        if (cancelled()) {
            return false;
        }
        const PXR_NS::SdfPath path = remap(prim.GetPath());
        const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(_look, path);
        if (!spec) {
            return failAt(path);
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
    }

    return true;
}

// A material kept at its own path outside the root needs its ancestors defined, or it is not
// defined in a stage the look composes into alone. The root's own ancestors stay overs.
bool
LookBaker::defineOutsideAncestors(const PXR_NS::SdfPath& path)
{
    for (PXR_NS::SdfPath ancestor = path.GetParentPath(); !ancestor.IsEmpty() && !ancestor.IsAbsoluteRootPath(); ancestor = ancestor.GetParentPath()) {
        if (_options.root.HasPrefix(ancestor)) {
            break;
        }
        const PXR_NS::SdfPrimSpecHandle spec = _look->GetPrimAtPath(ancestor);
        if (!spec) {
            return failAt(ancestor);
        }
        spec->SetSpecifier(PXR_NS::SdfSpecifierDef);
    }

    return true;
}

bool
LookBaker::defineMaterialsScope()
{
    if (_scopePath.IsEmpty()) {
        return true;
    }
    const PXR_NS::SdfPrimSpecHandle spec = overAt(_scopePath);
    if (!spec) {
        return failAt(_scopePath);
    }
    spec->SetSpecifier(PXR_NS::SdfSpecifierDef);
    // An existing prim keeps its own type; the def only makes the moved materials defined.
    if (!_stage->GetPrimAtPath(_scopePath)) {
        spec->SetTypeName("Scope");
    }

    return true;
}

bool
LookBaker::copyBindings()
{
    const PXR_NS::TfTokenVector bindingSchema(1, PXR_NS::TfToken(kMaterialBindingAPI));
    std::map<PXR_NS::SdfPath, PXR_NS::UsdPrim> collectionBound;

    for (const PXR_NS::UsdRelationship& rel : _bindings) {
        if (cancelled()) {
            return false;
        }
        const PXR_NS::UsdPrim prim = rel.GetPrim();
        const PXR_NS::SdfPath path = remap(prim.GetPath());
        const PXR_NS::SdfPrimSpecHandle spec = overAt(path);
        if (!spec) {
            return failAt(path);
        }
        addApiSchemas(spec, bindingSchema);
        if (!copyProperty(rel, spec)) {
            return false;
        }
        if (PXR_NS::UsdShadeMaterialBindingAPI::CollectionBinding::IsCollectionBindingRel(rel)) {
            collectionBound[path] = prim;
        }
    }
    // Collection bindings on one prim are ranked by property order, strongest first.
    for (const std::pair<const PXR_NS::SdfPath, PXR_NS::UsdPrim>& entry : collectionBound) {
        const std::vector<PXR_NS::TfToken> order = SceneNodeAuthoring::getCollectionBindingNames(entry.second);
        if (order.size() > 1) {
            _look->GetPrimAtPath(entry.first)->SetPropertyOrder(order);
        }
    }

    return true;
}

bool
LookBaker::copyCollections()
{
    std::set<PXR_NS::SdfPath> visited;

    while (!_pendingCollections.empty()) {
        const PXR_NS::SdfPath collectionPath = _pendingCollections.back();
        _pendingCollections.pop_back();
        if (!visited.insert(collectionPath).second) {
            continue;
        }
        const PXR_NS::UsdCollectionAPI collection = PXR_NS::UsdCollectionAPI::GetCollection(_stage, collectionPath);
        if (!collection) {
            _report->unresolvedCollections.push_back(collectionPath);
            continue;
        }
        const PXR_NS::UsdPrim prim = collection.GetPrim();
        const std::string base = PXR_NS::UsdTokens->collection.GetString() + ":" + collection.GetName().GetString();
        const PXR_NS::SdfPath path = remap(prim.GetPath());
        const PXR_NS::SdfPrimSpecHandle spec = overAt(path);
        if (!spec) {
            return failAt(path);
        }
        addApiSchemas(spec, PXR_NS::TfTokenVector(1, PXR_NS::TfToken(kCollectionAPIPrefix + collection.GetName().GetString())));
        const auto inCollection = [&base](const PXR_NS::TfToken& name) {
            return (name.GetString() == base) || startsWith(name.GetString(), base + ":");
        };
        for (const PXR_NS::UsdProperty& property : prim.GetAuthoredProperties(inCollection)) {
            if (!copyProperty(property, spec)) {
                return false;
            }
            if (!property.Is<PXR_NS::UsdRelationship>()) {
                continue;
            }
            PXR_NS::SdfPathVector targets;
            property.As<PXR_NS::UsdRelationship>().GetTargets(&targets);
            for (const PXR_NS::SdfPath& target : targets) {
                PXR_NS::TfToken name;
                if (PXR_NS::UsdCollectionAPI::IsCollectionAPIPath(target, &name)) {
                    _pendingCollections.push_back(target);
                }
            }
        }
    }

    return true;
} // LookBaker::copyCollections

bool
LookBaker::bake()
{
    const PXR_NS::SdfPath& root = _options.root;

    if (!_stage || !_look) {
        return fail(EffectInstance::tr("USD could not bake the look: there is no stage to read or layer to write."));
    }
    if (!root.IsAbsoluteRootPath() && !(root.IsAbsolutePath() && root.IsPrimPath())) {
        return fail(EffectInstance::tr("\"%1\" is not an absolute prim path.").arg(QString::fromStdString(root.GetString())));
    }
    const PXR_NS::UsdPrim rootPrim = root.IsAbsoluteRootPath() ? _stage->GetPseudoRoot() : _stage->GetPrimAtPath(root);
    if (!rootPrim) {
        return fail(EffectInstance::tr("The scene holds no prim at %1.").arg(QString::fromStdString(root.GetString())));
    }
    if ((_options.materialsLocation == eLookMaterialsLocationUnderRoot) && !PXR_NS::SdfPath::IsValidIdentifier(_options.materialsScope)) {
        return fail(EffectInstance::tr("\"%1\" is not a valid materials scope name.").arg(QString::fromStdString(_options.materialsScope)));
    }
    if (!gather(rootPrim)) {
        return false;
    }
    placeOutsideMaterials();

    PXR_NS::SdfChangeBlock changes;
    for (const PXR_NS::SdfPath& source : _sources) {
        if (!copyMaterial(source)) {
            return false;
        }
        _report->materials.push_back(source);
    }
    for (const PXR_NS::SdfPath& source : _outsideSources) {
        if (!copyMaterial(source)) {
            return false;
        }
        const PXR_NS::SdfPath baked = remap(source);
        if ((baked == source) && !defineOutsideAncestors(baked)) {
            return false;
        }
        _report->materials.push_back(baked);
    }
    if (!defineMaterialsScope() || !copyBindings() || !copyCollections()) {
        return false;
    }
    std::sort(_report->materials.begin(), _report->materials.end());
    if (root.IsRootPrimPath()) {
        _look->SetDefaultPrim(root.GetNameToken());
    }

    return true;
} // LookBaker::bake
} // anonymous namespace

namespace {
PXR_NS::SdfPath
replaceRoot(const PXR_NS::SdfPath& path,
            const PXR_NS::SdfPath& from,
            const PXR_NS::SdfPath& to)
{
    return path.HasPrefix(from) ? path.ReplacePrefix(from, to) : path;
}

// The value with every path under from moved to to; empty when it holds no paths.
PXR_NS::VtValue
remapPathValue(const PXR_NS::VtValue& value,
               const PXR_NS::SdfPath& from,
               const PXR_NS::SdfPath& to)
{
    if (value.IsHolding<PXR_NS::SdfPath>()) {
        return PXR_NS::VtValue(replaceRoot(value.UncheckedGet<PXR_NS::SdfPath>(), from, to));
    }
    if (value.IsHolding<PXR_NS::SdfPathVector>()) {
        PXR_NS::SdfPathVector paths = value.UncheckedGet<PXR_NS::SdfPathVector>();
        for (PXR_NS::SdfPath& path : paths) {
            path = replaceRoot(path, from, to);
        }

        return PXR_NS::VtValue(paths);
    }
    if (value.IsHolding<PXR_NS::SdfPathListOp>()) {
        PXR_NS::SdfPathListOp listOp = value.UncheckedGet<PXR_NS::SdfPathListOp>();
        listOp.ModifyOperations([&from, &to](const PXR_NS::SdfPath& path) -> std::optional<PXR_NS::SdfPath> {
            return replaceRoot(path, from, to);
        });

        return PXR_NS::VtValue(listOp);
    }
    if (value.IsHolding<PXR_NS::SdfPathExpression>()) {
        return PXR_NS::VtValue(value.UncheckedGet<PXR_NS::SdfPathExpression>().ReplacePrefix(from, to));
    }

    return PXR_NS::VtValue();
}

// An empty value when samples is not a time-sample map, so the caller copies it unscaled.
PXR_NS::VtValue
scaleTimeSamples(const PXR_NS::VtValue& samples,
                 double scale)
{
    if (!samples.IsHolding<PXR_NS::SdfTimeSampleMap>()) {
        return PXR_NS::VtValue();
    }
    PXR_NS::SdfTimeSampleMap scaled;
    for (const std::pair<const double, PXR_NS::VtValue>& sample : samples.UncheckedGet<PXR_NS::SdfTimeSampleMap>()) {
        scaled[sample.first * scale] = sample.second;
    }

    return PXR_NS::VtValue(scaled);
}

// Creates the ancestors of path in out, keeping the specifier and type the look gives them.
bool
defineAncestors(const PXR_NS::SdfLayerHandle& look,
                const PXR_NS::SdfLayerHandle& out,
                const PXR_NS::SdfPath& path)
{
    std::vector<PXR_NS::SdfPath> ancestors;

    for (PXR_NS::SdfPath ancestor = path.GetParentPath(); !ancestor.IsAbsoluteRootPath() && !ancestor.IsEmpty(); ancestor = ancestor.GetParentPath()) {
        ancestors.push_back(ancestor);
    }
    for (std::vector<PXR_NS::SdfPath>::const_reverse_iterator it = ancestors.rbegin(); it != ancestors.rend(); ++it) {
        if (out->GetPrimAtPath(*it)) {
            continue;
        }
        const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(out, *it);
        if (!spec) {
            return false;
        }
        const PXR_NS::SdfPrimSpecHandle source = look->GetPrimAtPath(*it);
        if (source) {
            spec->SetSpecifier(source->GetSpecifier());
            spec->SetTypeName(source->GetTypeName().GetString());
        }
    }

    return true;
}

// Prims the look defines that neither sit under sourceRoot nor lead to it.
void
collectOutsidePrims(const PXR_NS::SdfPrimSpecHandle& prim,
                    const PXR_NS::SdfPath& sourceRoot,
                    std::vector<PXR_NS::SdfPath>* outside)
{
    const PXR_NS::SdfPath& path = prim->GetPath();

    if (path.HasPrefix(sourceRoot)) {
        return;
    }
    if (!sourceRoot.HasPrefix(path)) {
        outside->push_back(path);

        return;
    }
    for (const PXR_NS::SdfPrimSpecHandle& child : prim->GetNameChildren()) {
        collectOutsidePrims(child, sourceRoot, outside);
    }
}

// Copies the look's subtree at source to target in out, moving the paths under source to target
// and scaling time samples by timeScale.
bool
copySubtree(const PXR_NS::SdfLayerHandle& look,
            const PXR_NS::SdfPath& source,
            const PXR_NS::SdfLayerHandle& out,
            const PXR_NS::SdfPath& target,
            double timeScale)
{
    const PXR_NS::SdfShouldCopyValueFn copyValue = [&source, &target, timeScale](PXR_NS::SdfSpecType specType,
                                                                                 const PXR_NS::TfToken& field,
                                                                                 const PXR_NS::SdfLayerHandle& srcLayer,
                                                                                 const PXR_NS::SdfPath& srcPath,
                                                                                 bool fieldInSrc,
                                                                                 const PXR_NS::SdfLayerHandle& dstLayer,
                                                                                 const PXR_NS::SdfPath& dstPath,
                                                                                 bool fieldInDst,
                                                                                 std::optional<PXR_NS::VtValue>* valueToCopy) {
        if (!PXR_NS::SdfShouldCopyValue(source, target, specType, field, srcLayer, srcPath, fieldInSrc, dstLayer, dstPath, fieldInDst, valueToCopy)) {
            return false;
        }
        if (fieldInSrc && (timeScale != 1.) && (field == PXR_NS::SdfFieldKeys->TimeSamples)) {
            const PXR_NS::VtValue scaled = scaleTimeSamples(valueToCopy->has_value() ? **valueToCopy : srcLayer->GetField(srcPath, field), timeScale);
            if (!scaled.IsEmpty()) {
                *valueToCopy = scaled;
            }
        } else if (fieldInSrc && !valueToCopy->has_value() && (source != target)) {
            const PXR_NS::VtValue remapped = remapPathValue(srcLayer->GetField(srcPath, field), source, target);
            if (!remapped.IsEmpty()) {
                *valueToCopy = remapped;
            }
        }

        return true;
    };
    const PXR_NS::SdfShouldCopyChildrenFn copyChildren = [&source, &target](const PXR_NS::TfToken& childrenField,
                                                                            const PXR_NS::SdfLayerHandle& srcLayer,
                                                                            const PXR_NS::SdfPath& srcPath,
                                                                            bool fieldInSrc,
                                                                            const PXR_NS::SdfLayerHandle& dstLayer,
                                                                            const PXR_NS::SdfPath& dstPath,
                                                                            bool fieldInDst,
                                                                            std::optional<PXR_NS::VtValue>* srcChildren,
                                                                            std::optional<PXR_NS::VtValue>* dstChildren) {
        return PXR_NS::SdfShouldCopyChildren(source, target, childrenField, srcLayer, srcPath, fieldInSrc, dstLayer, dstPath, fieldInDst, srcChildren, dstChildren);
    };

    return PXR_NS::SdfCopySpec(look, source, out, target, copyValue, copyChildren);
}

// Moves any path under source that the copy left in a relationship's targets or an attribute's
// connections in the subtree at target.
void
fixUpPathLists(const PXR_NS::SdfLayerHandle& out,
               const PXR_NS::SdfPath& source,
               const PXR_NS::SdfPath& target)
{
    std::vector<PXR_NS::SdfPath> properties;

    out->Traverse(target, [&properties](const PXR_NS::SdfPath& path) {
        if (path.IsPropertyPath()) {
            properties.push_back(path);
        }
    });
    const auto move = [&source, &target](const PXR_NS::SdfPath& path) -> std::optional<PXR_NS::SdfPath> {
        return replaceRoot(path, source, target);
    };
    for (const PXR_NS::SdfPath& path : properties) {
        if (const PXR_NS::SdfRelationshipSpecHandle relationship = out->GetRelationshipAtPath(path)) {
            relationship->GetTargetPathList().ModifyItemEdits(move);
        } else if (const PXR_NS::SdfAttributeSpecHandle attribute = out->GetAttributeAtPath(path)) {
            attribute->GetConnectionPathList().ModifyItemEdits(move);
        }
    }
}

struct LookBindingSpec {
    PXR_NS::SdfPath prim;
    PXR_NS::TfToken purpose;
    // Empty for a binding that names no material.
    PXR_NS::SdfPath material;
    bool collection = false;
    PXR_NS::SdfPath collectionPath;
};

std::vector<std::string>
splitName(const std::string& name)
{
    std::vector<std::string> parts;
    std::size_t begin = 0;

    for (;;) {
        const std::size_t colon = name.find(':', begin);
        parts.push_back(name.substr(begin, colon == std::string::npos ? std::string::npos : colon - begin));
        if (colon == std::string::npos) {
            break;
        }
        begin = colon + 1;
    }

    return parts;
}

std::vector<LookBindingSpec>
lookBindings(const PXR_NS::SdfLayerHandle& look,
             const PXR_NS::SdfPath& sourceRoot)
{
    std::vector<LookBindingSpec> bindings;
    const std::string& binding = PXR_NS::UsdShadeTokens->materialBinding.GetString();

    look->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& path) {
        if (!path.IsPropertyPath() || path.ContainsPrimVariantSelection() || !path.GetPrimPath().HasPrefix(sourceRoot)) {
            return;
        }
        const PXR_NS::SdfRelationshipSpecHandle relationship = look->GetRelationshipAtPath(path);
        const std::vector<std::string> parts = splitName(path.GetName());
        if (!relationship || (parts.size() < 2) || (parts[0] + ":" + parts[1] != binding)) {
            return;
        }
        LookBindingSpec spec;
        spec.prim = path.GetPrimPath();
        spec.collection = (parts.size() > 2) && (parts[2] == PXR_NS::UsdTokens->collection.GetString());
        if (spec.collection) {
            // material:binding:collection:<name> or material:binding:collection:<purpose>:<name>
            spec.purpose = (parts.size() > 4) ? PXR_NS::TfToken(parts[3]) : PXR_NS::UsdShadeTokens->allPurpose;
        } else {
            spec.purpose = (parts.size() > 2) ? PXR_NS::TfToken(parts[2]) : PXR_NS::UsdShadeTokens->allPurpose;
        }
        const PXR_NS::SdfPathVector targets = relationship->GetTargetPathList().GetAppliedItems();
        if (!spec.collection && !targets.empty()) {
            spec.material = targets.front();
        } else if (spec.collection && (targets.size() == 2)) {
            // A collection binding targets the collection, then the material.
            spec.collectionPath = targets[0];
            spec.material = targets[1];
        }
        bindings.push_back(spec);
    });

    return bindings;
}

// The prims the look's collection at collectionPath includes by name, less those it excludes.
// *byExpression tells whether the collection selects its members by a membership expression.
PXR_NS::SdfPathVector
collectionMembers(const PXR_NS::SdfLayerHandle& look,
                  const PXR_NS::SdfPath& collectionPath,
                  bool* byExpression)
{
    PXR_NS::TfToken name;

    *byExpression = false;
    if (!PXR_NS::UsdCollectionAPI::IsCollectionAPIPath(collectionPath, &name)) {
        return PXR_NS::SdfPathVector();
    }
    const std::string base = PXR_NS::UsdTokens->collection.GetString() + ":" + name.GetString() + ":";
    const PXR_NS::SdfAttributeSpecHandle expression = look->GetAttributeAtPath(collectionPath.GetPrimPath().AppendProperty(PXR_NS::TfToken(base + kMembershipExpression)));
    *byExpression = expression && expression->HasDefaultValue();
    const auto targetsOf = [&look, &collectionPath, &base](const char* relationship) {
        const PXR_NS::SdfRelationshipSpecHandle spec = look->GetRelationshipAtPath(collectionPath.GetPrimPath().AppendProperty(PXR_NS::TfToken(base + relationship)));

        return spec ? spec->GetTargetPathList().GetAppliedItems() : PXR_NS::SdfPathVector();
    };
    const PXR_NS::SdfPathVector excludes = targetsOf("excludes");
    PXR_NS::SdfPathVector members;
    for (const PXR_NS::SdfPath& path : targetsOf("includes")) {
        if (path.IsPrimPath() && (std::find(excludes.begin(), excludes.end(), path) == excludes.end())) {
            members.push_back(path);
        }
    }

    return members;
}

template <class T>
void
noteFinding(std::vector<T>* list,
            std::size_t* count,
            const T& finding)
{
    if (list->size() < static_cast<std::size_t>(kLookMaxPathsNamed)) {
        list->push_back(finding);
    }
    ++*count;
}
} // anonymous namespace

namespace SceneLook {
QString
namePaths(const std::vector<PXR_NS::SdfPath>& paths,
          std::size_t total)
{
    QStringList named;

    for (std::size_t i = 0; (i < paths.size()) && (i < static_cast<std::size_t>(kLookMaxPathsNamed)); ++i) {
        named += QString::fromStdString(paths[i].GetString());
    }
    QString list = named.join(QLatin1String(", "));
    const std::size_t shown = static_cast<std::size_t>(named.size());
    if (total > shown) {
        list = EffectInstance::tr("%1 and %2 more").arg(list).arg(static_cast<qulonglong>(total - shown));
    }

    return list;
}

bool
bakeLookInto(const PXR_NS::UsdStageRefPtr& stage,
             const LookBakeOptions& options,
             const PXR_NS::SdfLayerHandle& look,
             LookReport* report,
             std::string* errorMessage)
{
    LookReport scratch;
    LookReport* out = report ? report : &scratch;
    std::string error;

    *out = LookReport();
    LookBaker baker(stage, options, look, out, &error);
    const bool baked = baker.bake();
    if (!baked && errorMessage) {
        *errorMessage = error;
    }

    return baked;
}

PXR_NS::SdfLayerRefPtr
bakeLook(const PXR_NS::UsdStageRefPtr& stage,
         const LookBakeOptions& options,
         LookReport* report,
         std::string* errorMessage)
{
    const PXR_NS::SdfLayerRefPtr look = PXR_NS::SdfLayer::CreateAnonymous("look.usda");

    if (stage) {
        look->SetTimeCodesPerSecond(stage->GetTimeCodesPerSecond());
    }
    if (!bakeLookInto(stage, options, look, report, errorMessage)) {
        return PXR_NS::SdfLayerRefPtr();
    }

    return look;
}

bool
remapLook(const PXR_NS::SdfLayerHandle& look,
          const PXR_NS::SdfPath& sourceRoot,
          const PXR_NS::SdfPathVector& targets,
          const PXR_NS::SdfLayerHandle& out,
          LookRemapReport* report,
          std::string* errorMessage,
          const std::function<bool()>& aborted)
{
    LookRemapReport scratch;
    LookRemapReport* found = report ? report : &scratch;
    std::string scratchError;
    std::string* error = errorMessage ? errorMessage : &scratchError;

    *found = LookRemapReport();
    const auto fail = [&error](const QString& message) {
        *error = message.toStdString();

        return false;
    };
    if (!look || !out || (look == out)) {
        return fail(EffectInstance::tr("The look and the layer it is copied into must be two layers."));
    }
    if (!sourceRoot.IsPrimPath() || sourceRoot.IsAbsoluteRootPath()) {
        return fail(EffectInstance::tr("The source root must be a prim path."));
    }
    const PXR_NS::SdfPrimSpecHandle rootSpec = look->GetPrimAtPath(sourceRoot);
    if (!rootSpec) {
        return fail(EffectInstance::tr("The look holds nothing at %1.").arg(QString::fromStdString(sourceRoot.GetString())));
    }
    PXR_NS::SdfPathVector sortedTargets = targets;
    std::sort(sortedTargets.begin(), sortedTargets.end());
    sortedTargets.erase(std::unique(sortedTargets.begin(), sortedTargets.end()), sortedTargets.end());
    for (std::size_t i = 0; i < sortedTargets.size(); ++i) {
        const PXR_NS::SdfPath& target = sortedTargets[i];
        if (!target.IsPrimPath() || target.IsAbsoluteRootPath()) {
            return fail(EffectInstance::tr("%1 is not a prim path.").arg(QString::fromStdString(target.GetString())));
        }
        if ((target != sourceRoot) && target.HasPrefix(sourceRoot)) {
            return fail(EffectInstance::tr("The target %1 is inside the source root.").arg(QString::fromStdString(target.GetString())));
        }
        if ((i > 0) && target.HasPrefix(sortedTargets[i - 1])) {
            return fail(EffectInstance::tr("The target %1 is inside the target %2.").arg(QString::fromStdString(target.GetString()), QString::fromStdString(sortedTargets[i - 1].GetString())));
        }
    }

    // As USD scales a sublayer's samples to the stage's time codes.
    const double timeScale = out->GetTimeCodesPerSecond() / look->GetTimeCodesPerSecond();

    PXR_NS::SdfChangeBlock changes;
    std::vector<PXR_NS::SdfPath> outside;
    for (const PXR_NS::SdfPrimSpecHandle& top : look->GetPseudoRoot()->GetNameChildren()) {
        collectOutsidePrims(top, sourceRoot, &outside);
    }
    for (const PXR_NS::SdfPath& path : outside) {
        if (aborted && aborted()) {
            return fail(EffectInstance::tr("Applying the look was cancelled."));
        }
        if (!defineAncestors(look, out, path)) {
            return fail(EffectInstance::tr("USD could not author the parents of %1.").arg(QString::fromStdString(path.GetString())));
        }
        if (out->GetPrimAtPath(path)) {
            found->existingOutsidePrims.push_back(path);
        }
        if (!copySubtree(look, path, out, path, timeScale)) {
            return fail(EffectInstance::tr("USD could not copy %1.").arg(QString::fromStdString(path.GetString())));
        }
        found->outsidePrims.push_back(path);
    }
    for (const PXR_NS::SdfPath& target : sortedTargets) {
        if (aborted && aborted()) {
            return fail(EffectInstance::tr("Applying the look was cancelled."));
        }
        if (!defineAncestors(look, out, target) || !copySubtree(look, sourceRoot, out, target, timeScale)) {
            return fail(EffectInstance::tr("USD could not copy the look to %1.").arg(QString::fromStdString(target.GetString())));
        }
        if (target != sourceRoot) {
            fixUpPathLists(out, sourceRoot, target);
        }
    }

    return true;
}

std::vector<PXR_NS::SdfPath>
collectionsOutsideRoot(const PXR_NS::SdfLayerHandle& look,
                       const PXR_NS::SdfPath& sourceRoot)
{
    std::set<PXR_NS::SdfPath> outside;

    if (!look) {
        return std::vector<PXR_NS::SdfPath>();
    }
    for (const LookBindingSpec& binding : lookBindings(look, sourceRoot)) {
        if (binding.collection && !binding.collectionPath.IsEmpty() && !binding.collectionPath.GetPrimPath().HasPrefix(sourceRoot)) {
            outside.insert(binding.collectionPath);
        }
    }

    return std::vector<PXR_NS::SdfPath>(outside.begin(), outside.end());
}

LookCheckReport
checkLook(const PXR_NS::UsdStageRefPtr& stage,
          const PXR_NS::SdfLayerHandle& look,
          const LookMapping& mapping,
          const LookCheckOptions& options)
{
    LookCheckReport report;
    AbortPoll poll(options.aborted);

    if (!stage || !look) {
        return report;
    }
    PXR_NS::SdfPathVector targets = mapping.targets;
    if (targets.empty()) {
        targets.push_back(mapping.sourceRoot);
    }
    std::sort(targets.begin(), targets.end());
    targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
    struct BoundPrim {
        PXR_NS::SdfPath prim;
        PXR_NS::TfToken purpose;
        // Empty when the look authors no material on this prim itself.
        PXR_NS::SdfPath material;
    };
    std::vector<BoundPrim> bound;
    std::set<PXR_NS::SdfPath> expressionCollections;
    for (const LookBindingSpec& binding : lookBindings(look, mapping.sourceRoot)) {
        bound.push_back(BoundPrim { binding.prim, binding.purpose, binding.collection ? PXR_NS::SdfPath() : binding.material });
        if (binding.collection && !binding.material.IsEmpty()) {
            bool byExpression = false;
            for (const PXR_NS::SdfPath& member : collectionMembers(look, binding.collectionPath, &byExpression)) {
                bound.push_back(BoundPrim { member, binding.purpose, binding.material });
            }
            if (byExpression) {
                expressionCollections.insert(binding.collectionPath);
            }
        }
    }
    report.expressionCollections.assign(expressionCollections.begin(), expressionCollections.end());
    std::stable_sort(bound.begin(), bound.end(), [](const BoundPrim& a, const BoundPrim& b) {
        return a.prim < b.prim;
    });
    // A prim bound by several look bindings resolves to one of them; any of those is the look winning.
    std::map<std::pair<PXR_NS::SdfPath, PXR_NS::TfToken>, std::set<PXR_NS::SdfPath>> lookMaterials;
    for (const BoundPrim& entry : bound) {
        if (!entry.material.IsEmpty()) {
            lookMaterials[std::make_pair(entry.prim, entry.purpose)].insert(entry.material);
        }
    }

    std::set<PXR_NS::SdfPath> missing;
    std::set<PXR_NS::SdfPath> unloaded;
    std::set<PXR_NS::SdfPath> instanced;
    for (const PXR_NS::SdfPath& target : targets) {
        if (options.viaReference) {
            const PXR_NS::UsdPrim targetPrim = stage->GetPrimAtPath(target);
            if (targetPrim && targetPrim.IsInstanceProxy()) {
                if (instanced.insert(target).second) {
                    noteFinding(&report.instanceBlockedPrims, &report.instanceBlockedCount, target);
                }
                continue;
            }
        }
        std::set<std::pair<PXR_NS::SdfPath, PXR_NS::TfToken>> checked;
        for (const BoundPrim& entry : bound) {
            if (poll()) {
                report.aborted = true;

                return report;
            }
            const PXR_NS::SdfPath path = replaceRoot(entry.prim, mapping.sourceRoot, target);
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            if (!prim || !prim.IsDefined()) {
                // What an unloaded payload holds is unknown until it is loaded, so it is not missing.
                PXR_NS::UsdPrim nearest = prim;
                for (PXR_NS::SdfPath parent = path.GetParentPath(); !nearest && !parent.IsEmpty() && !parent.IsAbsoluteRootPath(); parent = parent.GetParentPath()) {
                    nearest = stage->GetPrimAtPath(parent);
                }
                if (nearest && nearest.IsActive() && !nearest.IsLoaded()) {
                    if (unloaded.insert(path).second) {
                        ++report.unloadedCount;
                    }
                } else if (missing.insert(path).second) {
                    noteFinding(&report.missingPrims, &report.missingCount, path);
                }
                continue;
            }
            if (prim.IsInstanceProxy() && !options.viaReference) {
                if (instanced.insert(path).second) {
                    noteFinding(&report.instanceBlockedPrims, &report.instanceBlockedCount, path);
                }
                continue;
            }
            const std::pair<PXR_NS::SdfPath, PXR_NS::TfToken> key(entry.prim, entry.purpose);
            if (entry.material.IsEmpty() || !checked.insert(key).second) {
                continue;
            }
            const PXR_NS::SdfPath resolved = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(entry.purpose).GetPath();
            bool lookWins = false;
            for (const PXR_NS::SdfPath& material : lookMaterials[key]) {
                lookWins = lookWins || (resolved == replaceRoot(material, mapping.sourceRoot, target));
            }
            if (!lookWins) {
                noteFinding(&report.overriddenBindings, &report.overriddenCount, LookOverriddenBinding { path, entry.purpose, replaceRoot(entry.material, mapping.sourceRoot, target), resolved });
            }
        }
    }

    return report;
}
} // namespace SceneLook

NATRON_NAMESPACE_EXIT
