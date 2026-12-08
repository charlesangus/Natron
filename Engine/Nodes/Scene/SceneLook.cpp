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
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <utility>

#include <QStringList>

#include "Engine/EffectInstance.h"
#include "Engine/Nodes/Scene/SceneComposedCopy.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"

#include <pxr/usd/sdf/copyUtils.h>
#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/sdf/pathExpression.h>
#include <pxr/usd/sdf/relationshipSpec.h>
#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/primTypeInfo.h>
#include <pxr/usd/usd/tokens.h>
#include <pxr/usd/usdGeom/subset.h>

NATRON_NAMESPACE_ENTER

namespace {
const char* const kMaterialBindingAPI = "MaterialBindingAPI";
const char* const kCollectionAPIPrefix = "CollectionAPI:";
const char* const kMembershipExpression = "membershipExpression";

bool
startsWith(const std::string& s,
           const std::string& prefix)
{
    return s.compare(0, prefix.size(), prefix) == 0;
}

bool
isBindingName(const PXR_NS::TfToken& name)
{
    const std::string& binding = PXR_NS::UsdShadeTokens->materialBinding.GetString();

    return (name.GetString() == binding) || startsWith(name.GetString(), binding + ":");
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
        , _copy(look)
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

    PXR_NS::SdfPath remap(const PXR_NS::SdfPath& path) const
    {
        return _copy.remap(path);
    }

    bool copyProperty(const PXR_NS::UsdProperty& property,
                      const PXR_NS::SdfPrimSpecHandle& primSpec)
    {
        return _copy.copyProperty(property, primSpec) || failAt(_copy.failedPath());
    }

    bool gather(const PXR_NS::UsdPrim& rootPrim);
    void placeOutsideMaterials();
    PXR_NS::SdfPrimSpecHandle overAt(const PXR_NS::SdfPath& path);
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
    ComposedCopy::AbortPoll _poll;
    ComposedCopy::Copier _copy;

    std::vector<PXR_NS::SdfPath> _rootMaterials;
    std::set<PXR_NS::SdfPath> _boundMaterials;
    std::vector<PXR_NS::UsdRelationship> _bindings;
    std::vector<PXR_NS::SdfPath> _pendingCollections;
    // Top-level material subtrees to copy, sorted so that renaming on collisions is stable.
    std::set<PXR_NS::SdfPath> _sources;
    std::vector<PXR_NS::SdfPath> _outsideSources;
    PXR_NS::SdfPath _scopePath;
};

bool
LookBaker::gather(const PXR_NS::UsdPrim& rootPrim)
{
    // Not UsdPrimIsLoaded: an unloaded payload is reported, not silently left out.
    const PXR_NS::Usd_PrimFlagsPredicate walked = _options.includeOvers ? PXR_NS::Usd_PrimFlagsPredicate(PXR_NS::UsdPrimIsActive && !PXR_NS::UsdPrimIsAbstract)
                                                                        : PXR_NS::Usd_PrimFlagsPredicate(PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract);
    const PXR_NS::UsdPrimRange range(rootPrim, PXR_NS::UsdTraverseInstanceProxies(walked));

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
        _copy.addMove(source, candidate);
        _report->movedMaterials.push_back(LookMovedMaterial { source, candidate });
    }
}

PXR_NS::SdfPrimSpecHandle
LookBaker::overAt(const PXR_NS::SdfPath& path)
{
    return PXR_NS::SdfCreatePrimInLayer(_look, path);
}

bool
LookBaker::copyMaterial(const PXR_NS::SdfPath& source)
{
    const PXR_NS::UsdPrim material = _stage->GetPrimAtPath(source);

    if (!material) {
        return true;
    }
    // A baked look read back defines its materials under an over root, so they are not UsdPrimIsDefined.
    const PXR_NS::Usd_PrimFlagsPredicate walked = _options.includeOvers ? PXR_NS::Usd_PrimFlagsPredicate(PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsLoaded && !PXR_NS::UsdPrimIsAbstract)
                                                                        : PXR_NS::Usd_PrimFlagsPredicate(PXR_NS::UsdPrimDefaultPredicate);
    for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(material, PXR_NS::UsdTraverseInstanceProxies(walked))) {
        if (cancelled()) {
            return false;
        }
        if (!_copy.copyPrim(prim, remap(prim.GetPath()))) {
            return failAt(_copy.failedPath());
        }
    }
    if (!_options.includeOvers || (remap(source) != source)) {
        return true;
    }
    // The scopes such a look defines between its root and a material stay defined, or the material is
    // not defined once the look composes over a scene that lacks them.
    for (PXR_NS::SdfPath ancestor = source.GetParentPath(); ancestor.HasPrefix(_options.root) && (ancestor != _options.root); ancestor = ancestor.GetParentPath()) {
        const PXR_NS::UsdPrim prim = _stage->GetPrimAtPath(ancestor);
        if (!prim || (prim.GetSpecifier() != PXR_NS::SdfSpecifierDef)) {
            continue;
        }
        const PXR_NS::SdfPrimSpecHandle spec = overAt(ancestor);
        if (!spec) {
            return failAt(ancestor);
        }
        spec->SetSpecifier(PXR_NS::SdfSpecifierDef);
        if (spec->GetTypeName().IsEmpty() && !prim.GetTypeName().IsEmpty()) {
            spec->SetTypeName(prim.GetTypeName().GetString());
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
        ComposedCopy::Copier::addApiSchemas(spec, bindingSchema);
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
        ComposedCopy::Copier::addApiSchemas(spec, PXR_NS::TfTokenVector(1, PXR_NS::TfToken(kCollectionAPIPrefix + collection.GetName().GetString())));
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

const PXR_NS::TfToken&
scopeTypeName()
{
    static const PXR_NS::TfToken name("Scope");

    return name;
}

// Creates the ancestors of path in out, keeping the specifier and type the look gives them. With
// to set, path lies under to, moved there from from in the look: its ancestors below to take the
// specifiers of the look's prims they came from, and to and its own ancestors, which the scene has,
// are overs. Those moved ancestors keep only a Scope type: the scene's own prims of that name may
// sit elsewhere, and a copied geometry type would add stray geometry there.
bool
defineAncestors(const PXR_NS::SdfLayerHandle& look,
                const PXR_NS::SdfLayerHandle& out,
                const PXR_NS::SdfPath& path,
                const PXR_NS::SdfPath& from = PXR_NS::SdfPath(),
                const PXR_NS::SdfPath& to = PXR_NS::SdfPath())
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
        PXR_NS::SdfPrimSpecHandle source;
        if (to.IsEmpty()) {
            source = look->GetPrimAtPath(*it);
        } else if ((*it != to) && it->HasPrefix(to)) {
            source = look->GetPrimAtPath(it->ReplacePrefix(to, from));
        }
        if (source) {
            spec->SetSpecifier(source->GetSpecifier());
            if (to.IsEmpty() || (source->GetTypeName() == scopeTypeName())) {
                spec->SetTypeName(source->GetTypeName().GetString());
            }
        }
    }

    return true;
}

// Makes scope a defined prim in out, so the prims under it are defined over a scene that lacks it.
// A type out already gives it stays.
bool
defineScope(const PXR_NS::SdfLayerHandle& out,
            const PXR_NS::SdfPath& scope)
{
    PXR_NS::SdfPrimSpecHandle spec = out->GetPrimAtPath(scope);

    if (!spec) {
        spec = PXR_NS::SdfCreatePrimInLayer(out, scope);
    }
    if (!spec) {
        return false;
    }
    spec->SetSpecifier(PXR_NS::SdfSpecifierDef);
    if (spec->GetTypeName().IsEmpty()) {
        spec->SetTypeName(scopeTypeName().GetString());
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

// Copies the look's subtree at source to destination in out, moving the paths under from to to in
// the values the copy leaves unmoved, and scaling time samples by timeScale.
bool
copySubtree(const PXR_NS::SdfLayerHandle& look,
            const PXR_NS::SdfPath& source,
            const PXR_NS::SdfLayerHandle& out,
            const PXR_NS::SdfPath& destination,
            const PXR_NS::SdfPath& from,
            const PXR_NS::SdfPath& to,
            double timeScale)
{
    const PXR_NS::SdfShouldCopyValueFn copyValue = [&source, &destination, &from, &to, timeScale](PXR_NS::SdfSpecType specType,
                                                                                                  const PXR_NS::TfToken& field,
                                                                                                  const PXR_NS::SdfLayerHandle& srcLayer,
                                                                                                  const PXR_NS::SdfPath& srcPath,
                                                                                                  bool fieldInSrc,
                                                                                                  const PXR_NS::SdfLayerHandle& dstLayer,
                                                                                                  const PXR_NS::SdfPath& dstPath,
                                                                                                  bool fieldInDst,
                                                                                                  std::optional<PXR_NS::VtValue>* valueToCopy) {
        if (!PXR_NS::SdfShouldCopyValue(source, destination, specType, field, srcLayer, srcPath, fieldInSrc, dstLayer, dstPath, fieldInDst, valueToCopy)) {
            return false;
        }
        if (fieldInSrc && (timeScale != 1.) && (field == PXR_NS::SdfFieldKeys->TimeSamples)) {
            const PXR_NS::VtValue scaled = scaleTimeSamples(valueToCopy->has_value() ? **valueToCopy : srcLayer->GetField(srcPath, field), timeScale);
            if (!scaled.IsEmpty()) {
                *valueToCopy = scaled;
            }
        } else if (fieldInSrc && !valueToCopy->has_value() && (from != to)) {
            const PXR_NS::VtValue remapped = remapPathValue(srcLayer->GetField(srcPath, field), from, to);
            if (!remapped.IsEmpty()) {
                *valueToCopy = remapped;
            }
        }

        return true;
    };
    const PXR_NS::SdfShouldCopyChildrenFn copyChildren = [&source, &destination](const PXR_NS::TfToken& childrenField,
                                                                                 const PXR_NS::SdfLayerHandle& srcLayer,
                                                                                 const PXR_NS::SdfPath& srcPath,
                                                                                 bool fieldInSrc,
                                                                                 const PXR_NS::SdfLayerHandle& dstLayer,
                                                                                 const PXR_NS::SdfPath& dstPath,
                                                                                 bool fieldInDst,
                                                                                 std::optional<PXR_NS::VtValue>* srcChildren,
                                                                                 std::optional<PXR_NS::VtValue>* dstChildren) {
        return PXR_NS::SdfShouldCopyChildren(source, destination, childrenField, srcLayer, srcPath, fieldInSrc, dstLayer, dstPath, fieldInDst, srcChildren, dstChildren);
    };

    return PXR_NS::SdfCopySpec(look, source, out, destination, copyValue, copyChildren);
}

// Shaders and node graphs outside a material are what its connections reach, so they move with the
// materials rather than being matched or placed like geometry.
bool
isShadingType(const PXR_NS::TfToken& typeName)
{
    static const PXR_NS::TfToken material("Material");
    static const PXR_NS::TfToken nodeGraph("NodeGraph");
    static const PXR_NS::TfToken shader("Shader");

    return (typeName == material) || (typeName == nodeGraph) || (typeName == shader);
}

// The shading prims the look defines under prim, not looking inside them.
void
collectMaterials(const PXR_NS::SdfPrimSpecHandle& prim,
                 PXR_NS::SdfPathVector* materials)
{
    for (const PXR_NS::SdfPrimSpecHandle& child : prim->GetNameChildren()) {
        if (isShadingType(child->GetTypeName())) {
            materials->push_back(child->GetPath());
        } else {
            collectMaterials(child, materials);
        }
    }
}

// The shading prim of materials that holds path; empty when none does.
PXR_NS::SdfPath
materialOf(const PXR_NS::SdfPath& path,
           const PXR_NS::SdfPathVector& materials)
{
    for (const PXR_NS::SdfPath& material : materials) {
        if (path.HasPrefix(material)) {
            return material;
        }
    }

    return PXR_NS::SdfPath();
}

bool
inMaterial(const PXR_NS::SdfPath& path,
           const PXR_NS::SdfPathVector& materials)
{
    return !materialOf(path, materials).IsEmpty();
}

struct LookShading {
    // The look's shading prims under the source root, in path order.
    PXR_NS::SdfPathVector materials;
    // Where each of them lands under LookMapping::materialsScope; empty without one.
    std::map<PXR_NS::SdfPath, PXR_NS::SdfPath> placed;
    std::vector<LookCollision> collisions;
};

LookShading
lookShading(const PXR_NS::SdfLayerHandle& look,
            const LookMapping& mapping)
{
    LookShading shading;
    const PXR_NS::SdfPath& root = mapping.sourceRoot;
    const PXR_NS::SdfPrimSpecHandle rootSpec = (look && root.IsPrimPath()) ? look->GetPrimAtPath(root) : PXR_NS::SdfPrimSpecHandle();

    if (!rootSpec) {
        return shading;
    }
    collectMaterials(rootSpec, &shading.materials);
    std::sort(shading.materials.begin(), shading.materials.end());
    const PXR_NS::SdfPath& scope = mapping.materialsScope;
    if (!scope.IsPrimPath() || scope.IsAbsoluteRootPath()) {
        return shading;
    }
    // Those already in the look's own scope of that name keep their names before any other.
    const PXR_NS::SdfPath ownScope = root.AppendChild(scope.GetNameToken());
    PXR_NS::SdfPathVector ordered;
    for (const PXR_NS::SdfPath& material : shading.materials) {
        if (material.GetParentPath() == ownScope) {
            ordered.push_back(material);
        }
    }
    for (const PXR_NS::SdfPath& material : shading.materials) {
        if (material.GetParentPath() != ownScope) {
            ordered.push_back(material);
        }
    }
    std::map<PXR_NS::SdfPath, PXR_NS::SdfPath> takenBy;
    for (const PXR_NS::SdfPath& source : ordered) {
        PXR_NS::SdfPath candidate = scope.AppendChild(source.GetNameToken());
        PXR_NS::SdfPath firstOccupant;
        for (int n = 1;; ++n) {
            const std::map<PXR_NS::SdfPath, PXR_NS::SdfPath>::const_iterator taken = takenBy.find(candidate);
            if (taken == takenBy.end()) {
                break;
            }
            if (firstOccupant.IsEmpty()) {
                firstOccupant = taken->second;
            }
            candidate = scope.AppendChild(PXR_NS::TfToken(source.GetName() + "_" + std::to_string(n)));
        }
        if (!firstOccupant.IsEmpty()) {
            shading.collisions.push_back(LookCollision { firstOccupant, source, candidate });
        }
        takenBy[candidate] = source;
        shading.placed[source] = candidate;
    }

    return shading;
}

using LookNames = std::map<PXR_NS::SdfPath, PXR_NS::SdfPathVector>;
using PlaceFn = std::function<PXR_NS::SdfPathVector(const PXR_NS::SdfPath&)>;

// The paths a look path lands on for target; named is null when the look lands by path.
PXR_NS::SdfPathVector
placePath(const PXR_NS::SdfPath& path,
          const LookMapping& mapping,
          const LookShading& shading,
          const PXR_NS::SdfPath& target,
          const LookNames* named)
{
    const PXR_NS::SdfPath& root = mapping.sourceRoot;

    if (!path.HasPrefix(root)) {
        return PXR_NS::SdfPathVector(1, path);
    }
    const PXR_NS::SdfPath material = materialOf(path, shading.materials);
    if (!material.IsEmpty()) {
        const std::map<PXR_NS::SdfPath, PXR_NS::SdfPath>::const_iterator placed = shading.placed.find(material);
        if (placed != shading.placed.end()) {
            return PXR_NS::SdfPathVector(1, path.ReplacePrefix(material, placed->second));
        }

        return PXR_NS::SdfPathVector(1, path.ReplacePrefix(root, target));
    }
    if (!named) {
        return PXR_NS::SdfPathVector(1, path.ReplacePrefix(root, target));
    }
    // A path below a look prim that matched by name moves with that prim.
    for (PXR_NS::SdfPath prim = path.GetPrimPath(); prim.HasPrefix(root); prim = prim.GetParentPath()) {
        if (prim == root) {
            return PXR_NS::SdfPathVector(1, path.ReplacePrefix(root, target));
        }
        const LookNames::const_iterator found = named->find(prim);
        if (found != named->end()) {
            PXR_NS::SdfPathVector placed;
            for (const PXR_NS::SdfPath& match : found->second) {
                placed.push_back(path.ReplacePrefix(prim, match));
            }

            return placed;
        }
    }

    return PXR_NS::SdfPathVector();
}

PXR_NS::SdfPathVector
listOpItems(const PXR_NS::SdfPathListOp& op)
{
    PXR_NS::SdfPathVector items;

    for (const PXR_NS::SdfPathVector& list : { op.GetExplicitItems(), op.GetPrependedItems(), op.GetAppendedItems(), op.GetDeletedItems() }) {
        items.insert(items.end(), list.begin(), list.end());
    }

    return items;
}

// op with each item replaced by the paths it lands on, without duplicates, which list ops refuse.
PXR_NS::SdfPathListOp
placeListOp(const PXR_NS::SdfPathListOp& op,
            const PlaceFn& place)
{
    const auto placeItems = [&place](const PXR_NS::SdfPathVector& items) {
        PXR_NS::SdfPathVector placed;
        std::set<PXR_NS::SdfPath> seen;
        for (const PXR_NS::SdfPath& item : items) {
            for (const PXR_NS::SdfPath& path : place(item)) {
                if (seen.insert(path).second) {
                    placed.push_back(path);
                }
            }
        }

        return placed;
    };
    PXR_NS::SdfPathListOp placed;

    if (op.IsExplicit()) {
        placed.SetExplicitItems(placeItems(op.GetExplicitItems()));

        return placed;
    }
    placed.SetPrependedItems(placeItems(op.GetPrependedItems()));
    placed.SetAppendedItems(placeItems(op.GetAppendedItems()));
    placed.SetDeletedItems(placeItems(op.GetDeletedItems()));

    return placed;
}

// Sets the targets or connections of out's property at destination to those of the look's at
// source, placed.
void
placeProperty(const PXR_NS::SdfLayerHandle& look,
              const PXR_NS::SdfPath& source,
              const PXR_NS::SdfLayerHandle& out,
              const PXR_NS::SdfPath& destination,
              const PlaceFn& place)
{
    for (const PXR_NS::TfToken& field : { PXR_NS::SdfFieldKeys->TargetPaths, PXR_NS::SdfFieldKeys->ConnectionPaths }) {
        PXR_NS::SdfPathListOp paths;
        if (look->HasField(source, field, &paths)) {
            out->SetField(destination, field, placeListOp(paths, place));
        }
    }
}

// placeProperty() for every property of out's subtree at destination, copied from the look's
// subtree at source.
void
placeSubtree(const PXR_NS::SdfLayerHandle& look,
             const PXR_NS::SdfPath& source,
             const PXR_NS::SdfLayerHandle& out,
             const PXR_NS::SdfPath& destination,
             const PlaceFn& place)
{
    std::vector<PXR_NS::SdfPath> properties;

    out->Traverse(destination, [&properties](const PXR_NS::SdfPath& path) {
        if (path.IsPropertyPath()) {
            properties.push_back(path);
        }
    });
    for (const PXR_NS::SdfPath& path : properties) {
        placeProperty(look, path.ReplacePrefix(destination, source), out, path, place);
    }
}

// Removes from out the copies at target of the look's materials under root, and the prims that
// only held them, which would otherwise stay behind as empty prims among the target's own.
void
removeMaterials(const PXR_NS::SdfLayerHandle& out,
                const PXR_NS::SdfPath& root,
                const PXR_NS::SdfPath& target,
                const PXR_NS::SdfPathVector& materials)
{
    for (const PXR_NS::SdfPath& material : materials) {
        PXR_NS::SdfPath path = material.ReplacePrefix(root, target);
        while ((path != target) && path.HasPrefix(target)) {
            const PXR_NS::SdfPrimSpecHandle spec = out->GetPrimAtPath(path);
            const PXR_NS::SdfPrimSpecHandle parent = out->GetPrimAtPath(path.GetParentPath());
            if (!spec || !parent) {
                break;
            }
            parent->RemoveNameChild(spec);
            path = path.GetParentPath();
            const PXR_NS::SdfPrimSpecHandle left = out->GetPrimAtPath(path);
            if (!left || !left->GetNameChildren().empty() || !left->GetProperties().empty()) {
                break;
            }
        }
    }
}

const char* const kIncludesSuffix = ":includes";
const char* const kExcludesSuffix = ":excludes";

bool
isIncludesName(const std::string& name)
{
    const std::string prefix = PXR_NS::UsdTokens->collection.GetString() + ":";
    const std::size_t suffix = std::strlen(kIncludesSuffix);

    return startsWith(name, prefix) && (name.size() > prefix.size() + suffix) && (name.compare(name.size() - suffix, suffix, kIncludesSuffix) == 0);
}

// The prims the look's collections under root include, outside its materials.
std::set<PXR_NS::SdfPath>
includedLookPrims(const PXR_NS::SdfLayerHandle& look,
                  const PXR_NS::SdfPath& root,
                  const PXR_NS::SdfPathVector& materials)
{
    std::set<PXR_NS::SdfPath> prims;

    look->Traverse(root, [&](const PXR_NS::SdfPath& path) {
        if (!path.IsPropertyPath() || path.ContainsPrimVariantSelection() || !isIncludesName(path.GetName())) {
            return;
        }
        const PXR_NS::SdfRelationshipSpecHandle includes = look->GetRelationshipAtPath(path);
        if (!includes) {
            return;
        }
        for (const PXR_NS::SdfPath& item : includes->GetTargetPathList().GetAppliedItems()) {
            if (item.IsPrimPath() && item.HasPrefix(root) && !inMaterial(item, materials)) {
                prims.insert(item);
            }
        }
    });

    return prims;
}

// In the look, a prim another collection includes is outside this collection unless it sits under
// one of its includes. Matching by name can nest it under one, where this collection would expand
// over it and, if its binding ranks stronger, bind it with another material than the look does;
// excluding it keeps the look's material on it.
bool
excludeRenested(const PXR_NS::SdfLayerHandle& look,
                const PXR_NS::SdfPath& sourceIncludes,
                const PXR_NS::SdfLayerHandle& out,
                const PXR_NS::SdfPath& destinationIncludes,
                const std::set<PXR_NS::SdfPath>& included,
                const PlaceFn& place)
{
    const PXR_NS::SdfRelationshipSpecHandle includes = look->GetRelationshipAtPath(sourceIncludes);

    if (!includes) {
        return true;
    }
    PXR_NS::SdfPathVector own;
    for (const PXR_NS::SdfPath& item : includes->GetTargetPathList().GetAppliedItems()) {
        if (item.IsPrimPath()) {
            own.push_back(item);
        }
    }
    std::vector<PXR_NS::SdfPathVector> ownPlaced;
    for (const PXR_NS::SdfPath& item : own) {
        ownPlaced.push_back(place(item));
    }
    PXR_NS::SdfPathVector excluded;
    for (const PXR_NS::SdfPath& prim : included) {
        const bool member = std::any_of(own.begin(), own.end(), [&prim](const PXR_NS::SdfPath& item) {
            return prim.HasPrefix(item);
        });
        if (member) {
            continue;
        }
        for (const PXR_NS::SdfPath& placed : place(prim)) {
            for (const PXR_NS::SdfPathVector& items : ownPlaced) {
                const bool nested = std::any_of(items.begin(), items.end(), [&placed](const PXR_NS::SdfPath& item) {
                    return (placed != item) && placed.HasPrefix(item);
                });
                if (nested && (std::find(excluded.begin(), excluded.end(), placed) == excluded.end())) {
                    excluded.push_back(placed);
                }
            }
        }
    }
    if (excluded.empty()) {
        return true;
    }
    const std::string includesName = sourceIncludes.GetName();
    const std::string excludesName = includesName.substr(0, includesName.size() - std::strlen(kIncludesSuffix)) + kExcludesSuffix;
    const PXR_NS::SdfPath destination = destinationIncludes.GetPrimPath().AppendProperty(PXR_NS::TfToken(excludesName));
    if (!out->GetRelationshipAtPath(destination)) {
        const PXR_NS::SdfPrimSpecHandle owner = out->GetPrimAtPath(destination.GetPrimPath());
        if (!owner || !PXR_NS::SdfRelationshipSpec::New(owner, excludesName, false)) {
            return false;
        }
    }
    PXR_NS::SdfPathListOp paths;
    out->HasField(destination, PXR_NS::SdfFieldKeys->TargetPaths, &paths);
    if (paths.IsExplicit()) {
        PXR_NS::SdfPathVector items = paths.GetExplicitItems();
        for (const PXR_NS::SdfPath& path : excluded) {
            if (std::find(items.begin(), items.end(), path) == items.end()) {
                items.push_back(path);
            }
        }
        paths.SetExplicitItems(items);
    } else {
        PXR_NS::SdfPathVector items = paths.GetPrependedItems();
        for (const PXR_NS::SdfPath& path : excluded) {
            if (std::find(items.begin(), items.end(), path) == items.end()) {
                items.push_back(path);
            }
        }
        paths.SetPrependedItems(items);
    }
    out->SetField(destination, PXR_NS::SdfFieldKeys->TargetPaths, paths);

    return true;
}

// Copies the properties and applied API schemas of the look's prim at source onto an over at
// destination in out, leaving any property out already holds there.
bool
copyOnto(const PXR_NS::SdfLayerHandle& look,
         const PXR_NS::SdfPath& source,
         const PXR_NS::SdfLayerHandle& out,
         const PXR_NS::SdfPath& destination,
         const PXR_NS::SdfPath& sourceRoot,
         const PXR_NS::SdfPath& target,
         double timeScale,
         const PlaceFn& place,
         const std::set<PXR_NS::SdfPath>& included)
{
    const PXR_NS::SdfPrimSpecHandle from = look->GetPrimAtPath(source);

    if (!from) {
        return true;
    }
    const PXR_NS::SdfPrimSpecHandle onto = out->GetPrimAtPath(destination) ? out->GetPrimAtPath(destination) : PXR_NS::SdfCreatePrimInLayer(out, destination);
    if (!onto) {
        return false;
    }
    PXR_NS::SdfTokenListOp schemas;
    if (look->HasField(source, PXR_NS::UsdTokens->apiSchemas, &schemas)) {
        ComposedCopy::Copier::addApiSchemas(onto, schemas.GetAppliedItems());
    }
    // Excludes are added once every property is copied, so the look's own excludes are not skipped
    // as already held.
    PXR_NS::SdfPathVector copiedIncludes;
    for (const PXR_NS::SdfPropertySpecHandle& property : from->GetProperties()) {
        const PXR_NS::SdfPath sourceProperty = property->GetPath();
        const PXR_NS::SdfPath destinationProperty = destination.AppendProperty(sourceProperty.GetNameToken());
        if (out->HasSpec(destinationProperty)) {
            continue;
        }
        if (!copySubtree(look, sourceProperty, out, destinationProperty, sourceRoot, target, timeScale)) {
            return false;
        }
        placeProperty(look, sourceProperty, out, destinationProperty, place);
        if (isIncludesName(sourceProperty.GetName())) {
            copiedIncludes.push_back(sourceProperty);
        }
    }
    for (const PXR_NS::SdfPath& includes : copiedIncludes) {
        if (!excludeRenested(look, includes, out, destination.AppendProperty(includes.GetNameToken()), included, place)) {
            return false;
        }
    }
    // Property order ranks the collection bindings on a prim; without it USD ranks them by name,
    // so a mesh's collection, which expands to its subsets, could outrank a subset's own.
    const std::vector<PXR_NS::TfToken> lookOrder = from->GetPropertyOrder();
    if (!lookOrder.empty()) {
        std::vector<PXR_NS::TfToken> order = lookOrder;
        for (const PXR_NS::TfToken& name : onto->GetPropertyOrder()) {
            if (std::find(lookOrder.begin(), lookOrder.end(), name) == lookOrder.end()) {
                order.push_back(name);
            }
        }
        onto->SetPropertyOrder(order);
    }

    return true;
}

// The look prims under root, outside its materials, that matching by name places: those holding
// properties or applied API schemas, and those a relationship or connection of the look names.
std::set<PXR_NS::SdfPath>
namedLookPrims(const PXR_NS::SdfLayerHandle& look,
               const PXR_NS::SdfPath& root,
               const PXR_NS::SdfPathVector& materials)
{
    std::set<PXR_NS::SdfPath> prims;
    const auto add = [&prims, &root, &materials](const PXR_NS::SdfPath& prim) {
        if (prim.IsPrimPath() && (prim != root) && prim.HasPrefix(root) && !inMaterial(prim, materials)) {
            prims.insert(prim);
        }
    };

    look->Traverse(root, [&](const PXR_NS::SdfPath& path) {
        if (path.ContainsPrimVariantSelection() || inMaterial(path, materials)) {
            return;
        }
        if (path.IsPrimPath() && look->HasField(path, PXR_NS::UsdTokens->apiSchemas)) {
            add(path);
        }
        if (!path.IsPropertyPath()) {
            return;
        }
        add(path.GetPrimPath());
        for (const PXR_NS::TfToken& field : { PXR_NS::SdfFieldKeys->TargetPaths, PXR_NS::SdfFieldKeys->ConnectionPaths }) {
            PXR_NS::SdfPathListOp paths;
            if (look->HasField(path, field, &paths)) {
                for (const PXR_NS::SdfPath& item : listOpItems(paths)) {
                    add(item.GetPrimPath());
                }
            }
        }
    });

    return prims;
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

QString
purposeName(const PXR_NS::TfToken& purpose)
{
    return purpose.IsEmpty() ? EffectInstance::tr("all purposes") : QString::fromStdString(purpose.GetString());
}

QStringList
describeCheck(const LookCheckReport& report)
{
    QStringList lines;

    if (report.missingCount > 0) {
        lines += EffectInstance::tr("The scene has no prim at these paths the look binds, so their bindings bind nothing: %1")
                     .arg(namePaths(report.missingPrims, report.missingCount));
    }
    if (report.overriddenCount > 0) {
        QStringList named;
        for (const LookOverriddenBinding& binding : report.overriddenBindings) {
            const QString resolved = binding.resolved.IsEmpty() ? EffectInstance::tr("no material") : QString::fromStdString(binding.resolved.GetString());
            named += EffectInstance::tr("%1 (%2) resolves to %3, not %4")
                         .arg(QString::fromStdString(binding.prim.GetString()))
                         .arg(purposeName(binding.purpose))
                         .arg(resolved)
                         .arg(QString::fromStdString(binding.authored.GetString()));
        }
        QString list = named.join(QLatin1String("; "));
        const std::size_t shown = (std::size_t)named.size();
        if (report.overriddenCount > shown) {
            list = EffectInstance::tr("%1 and %2 more").arg(list).arg((qulonglong)(report.overriddenCount - shown));
        }
        lines += EffectInstance::tr("A stronger opinion binds another material: %1").arg(list);
    }
    if (report.instanceBlockedCount > 0) {
        lines += EffectInstance::tr("These prims sit inside instances, where USD ignores the look's bindings: %1")
                     .arg(namePaths(report.instanceBlockedPrims, report.instanceBlockedCount));
    }
    if (report.unloadedCount > 0) {
        lines += EffectInstance::tr("%1 prims the look binds lie below payloads that are not loaded, so they are not checked.")
                     .arg((qulonglong)report.unloadedCount);
    }
    if (!report.expressionCollections.empty()) {
        lines += EffectInstance::tr("These collections the look binds select their members by expression, so the prims they "
                                    "bind are not checked: %1")
                     .arg(namePaths(report.expressionCollections, report.expressionCollections.size()));
    }

    return lines;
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
    LookMapping mapping;

    mapping.sourceRoot = sourceRoot;
    mapping.targets = targets;

    return remapLook(look, mapping, out, report, errorMessage, aborted);
}

bool
remapLook(const PXR_NS::SdfLayerHandle& look,
          const LookMapping& mapping,
          const PXR_NS::SdfLayerHandle& out,
          LookRemapReport* report,
          std::string* errorMessage,
          const std::function<bool()>& aborted)
{
    LookRemapReport scratch;
    LookRemapReport* found = report ? report : &scratch;
    std::string scratchError;
    std::string* error = errorMessage ? errorMessage : &scratchError;
    const PXR_NS::SdfPath& sourceRoot = mapping.sourceRoot;
    const PXR_NS::SdfPath& materialsScope = mapping.materialsScope;

    *found = LookRemapReport();
    const auto fail = [&error](const QString& message) {
        *error = message.toStdString();

        return false;
    };
    const auto pathName = [](const PXR_NS::SdfPath& path) {
        return QString::fromStdString(path.GetString());
    };
    if (!look || !out || (look == out)) {
        return fail(EffectInstance::tr("The look and the layer it is copied into must be two layers."));
    }
    if (!sourceRoot.IsPrimPath() || sourceRoot.IsAbsoluteRootPath()) {
        return fail(EffectInstance::tr("The source root must be a prim path."));
    }
    if (!materialsScope.IsEmpty() && (!materialsScope.IsPrimPath() || materialsScope.IsAbsoluteRootPath())) {
        return fail(EffectInstance::tr("%1 is not a prim path.").arg(pathName(materialsScope)));
    }
    const PXR_NS::SdfPrimSpecHandle rootSpec = look->GetPrimAtPath(sourceRoot);
    if (!rootSpec) {
        return fail(EffectInstance::tr("The look holds nothing at %1.").arg(pathName(sourceRoot)));
    }
    PXR_NS::SdfPathVector sortedTargets = mapping.targets;
    std::sort(sortedTargets.begin(), sortedTargets.end());
    sortedTargets.erase(std::unique(sortedTargets.begin(), sortedTargets.end()), sortedTargets.end());
    for (std::size_t i = 0; i < sortedTargets.size(); ++i) {
        const PXR_NS::SdfPath& target = sortedTargets[i];
        if (!target.IsPrimPath() || target.IsAbsoluteRootPath()) {
            return fail(EffectInstance::tr("%1 is not a prim path.").arg(pathName(target)));
        }
        if ((target != sourceRoot) && target.HasPrefix(sourceRoot)) {
            return fail(EffectInstance::tr("The target %1 is inside the source root.").arg(pathName(target)));
        }
        if ((i > 0) && target.HasPrefix(sortedTargets[i - 1])) {
            return fail(EffectInstance::tr("The target %1 is inside the target %2.").arg(pathName(target), pathName(sortedTargets[i - 1])));
        }
    }
    const LookShading shading = lookShading(look, mapping);
    const PXR_NS::SdfPathVector& materials = shading.materials;
    const bool materialsOnce = !materialsScope.IsEmpty();
    // A target above the scope is fine: the shading prims are copied after every target, over
    // whatever the target's copy left there.
    for (const PXR_NS::SdfPath& target : sortedTargets) {
        for (const std::pair<const PXR_NS::SdfPath, PXR_NS::SdfPath>& placed : shading.placed) {
            if (target.HasPrefix(placed.second)) {
                return fail(EffectInstance::tr("The look's material %1 would land at %2, which holds the target %3.")
                                .arg(pathName(placed.first), pathName(placed.second), pathName(target)));
            }
        }
    }

    // As USD scales a sublayer's samples to the stage's time codes.
    const double timeScale = out->GetTimeCodesPerSecond() / look->GetTimeCodesPerSecond();
    const bool byName = (mapping.matchBy == eLookMatchName);
    const LookNames noNames;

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
            return fail(EffectInstance::tr("USD could not author the parents of %1.").arg(pathName(path)));
        }
        if (out->GetPrimAtPath(path)) {
            found->existingOutsidePrims.push_back(path);
        }
        if (!copySubtree(look, path, out, path, path, path, timeScale)) {
            return fail(EffectInstance::tr("USD could not copy %1.").arg(pathName(path)));
        }
        found->outsidePrims.push_back(path);
    }
    const auto copyMaterials = [&](const PXR_NS::SdfPath& base, const PlaceFn& place) {
        for (const PXR_NS::SdfPath& material : materials) {
            const PXR_NS::SdfPath placed = material.ReplacePrefix(sourceRoot, base);
            if (!defineAncestors(look, out, placed, sourceRoot, base) || !copySubtree(look, material, out, placed, sourceRoot, base, timeScale)) {
                return false;
            }
            placeSubtree(look, material, out, placed, place);
        }

        return true;
    };
    const std::set<PXR_NS::SdfPath> lookPrims = byName ? namedLookPrims(look, sourceRoot, materials) : std::set<PXR_NS::SdfPath>();
    const std::set<PXR_NS::SdfPath> included = byName ? includedLookPrims(look, sourceRoot, materials) : std::set<PXR_NS::SdfPath>();
    for (const PXR_NS::SdfPath& target : sortedTargets) {
        if (aborted && aborted()) {
            return fail(EffectInstance::tr("Applying the look was cancelled."));
        }
        const LookNames* named = nullptr;
        if (byName) {
            const std::map<PXR_NS::SdfPath, LookNames>::const_iterator names = mapping.named.find(target);
            named = (names != mapping.named.end()) ? &names->second : &noNames;
        }
        const PlaceFn place = [&mapping, &shading, &target, named](const PXR_NS::SdfPath& path) {
            return placePath(path, mapping, shading, target, named);
        };
        const QString failed = EffectInstance::tr("USD could not copy the look to %1.").arg(pathName(target));
        if (!byName) {
            if (!defineAncestors(look, out, target) || !copySubtree(look, sourceRoot, out, target, sourceRoot, target, timeScale)) {
                return fail(failed);
            }
            if (materialsOnce) {
                removeMaterials(out, sourceRoot, target, materials);
            }
            placeSubtree(look, sourceRoot, out, target, place);
            continue;
        }
        if (!copyOnto(look, sourceRoot, out, target, sourceRoot, target, timeScale, place, included)) {
            return fail(failed);
        }
        for (const PXR_NS::SdfPath& lookPrim : lookPrims) {
            const LookNames::const_iterator matches = named->find(lookPrim);
            if (matches == named->end()) {
                continue;
            }
            for (const PXR_NS::SdfPath& match : matches->second) {
                if (!copyOnto(look, lookPrim, out, match, sourceRoot, target, timeScale, place, included)) {
                    return fail(failed);
                }
            }
        }
        if (!materialsOnce && !copyMaterials(target, place)) {
            return fail(failed);
        }
    }
    if (materialsOnce && !materials.empty()) {
        // A path from a material into the geometry under the source root can follow one target
        // only; it follows the first.
        const PXR_NS::SdfPath first = sortedTargets.empty() ? sourceRoot : sortedTargets.front();
        const LookNames* named = nullptr;
        if (byName && !sortedTargets.empty()) {
            const std::map<PXR_NS::SdfPath, LookNames>::const_iterator names = mapping.named.find(first);
            named = (names != mapping.named.end()) ? &names->second : &noNames;
        }
        const PlaceFn place = [&mapping, &shading, &first, named](const PXR_NS::SdfPath& path) {
            return placePath(path, mapping, shading, first, named);
        };
        if (!defineScope(out, materialsScope)) {
            return fail(EffectInstance::tr("USD could not author %1.").arg(pathName(materialsScope)));
        }
        for (const std::pair<const PXR_NS::SdfPath, PXR_NS::SdfPath>& placed : shading.placed) {
            if (!copySubtree(look, placed.first, out, placed.second, placed.first, placed.second, timeScale)) {
                return fail(EffectInstance::tr("USD could not copy the look's material %1 to %2.").arg(pathName(placed.first), pathName(placed.second)));
            }
            placeSubtree(look, placed.first, out, placed.second, place);
        }
    }

    return true;
}

std::vector<LookCollision>
materialCollisions(const PXR_NS::SdfLayerHandle& look,
                   const LookMapping& mapping)
{
    return lookShading(look, mapping).collisions;
}

LookNameReport
matchByName(const PXR_NS::UsdStageRefPtr& stage,
            const PXR_NS::SdfLayerHandle& look,
            LookMapping* mapping,
            const std::function<bool()>& aborted)
{
    LookNameReport report;
    ComposedCopy::AbortPoll poll(aborted);

    if (!mapping) {
        return report;
    }
    mapping->named.clear();
    const PXR_NS::SdfPath& root = mapping->sourceRoot;
    const PXR_NS::SdfPrimSpecHandle rootSpec = (stage && look && root.IsPrimPath()) ? look->GetPrimAtPath(root) : PXR_NS::SdfPrimSpecHandle();
    if (!rootSpec) {
        return report;
    }
    const std::set<PXR_NS::SdfPath> lookPrims = namedLookPrims(look, root, lookShading(look, *mapping).materials);
    PXR_NS::SdfPathVector targets = mapping->targets;
    std::sort(targets.begin(), targets.end());
    targets.erase(std::unique(targets.begin(), targets.end()), targets.end());

    std::map<PXR_NS::SdfPath, PXR_NS::SdfPathVector> claimed;
    for (const PXR_NS::SdfPath& target : targets) {
        LookNames& named = mapping->named[target];
        std::map<PXR_NS::TfToken, std::vector<PXR_NS::UsdPrim>> byName;
        std::size_t unloaded = 0;
        const PXR_NS::UsdPrim targetPrim = stage->GetPrimAtPath(target);
        if (targetPrim) {
            const PXR_NS::UsdPrimRange range(targetPrim, PXR_NS::UsdTraverseInstanceProxies(PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract));
            for (const PXR_NS::UsdPrim& prim : range) {
                if (poll()) {
                    report.aborted = true;

                    return report;
                }
                if (prim.HasAuthoredPayloads() && !prim.IsLoaded()) {
                    ++unloaded;
                }
                if (prim.GetPath() != target) {
                    byName[prim.GetName()].push_back(prim);
                }
            }
        }
        report.unloadedCount += unloaded;
        // The matches of any look prim, by its path; a subset's parent need not be one of lookPrims.
        std::map<PXR_NS::SdfPath, PXR_NS::SdfPathVector> resolved;
        std::function<PXR_NS::SdfPathVector(const PXR_NS::SdfPath&)> matchesOf = [&](const PXR_NS::SdfPath& lookPrim) -> PXR_NS::SdfPathVector {
            const std::map<PXR_NS::SdfPath, PXR_NS::SdfPathVector>::const_iterator known = resolved.find(lookPrim);
            if (known != resolved.end()) {
                return known->second;
            }
            const PXR_NS::SdfPath lookParent = lookPrim.GetParentPath();
            PXR_NS::SdfPathVector matches;
            const std::map<PXR_NS::TfToken, std::vector<PXR_NS::UsdPrim>>::const_iterator candidates = byName.find(lookPrim.GetNameToken());
            if (candidates != byName.end()) {
                for (const PXR_NS::UsdPrim& candidate : candidates->second) {
                    // Subsets share names such as "top" across meshes, so one belongs to a mesh
                    // that the look prim's parent matches.
                    if (candidate.IsA<PXR_NS::UsdGeomSubset>()) {
                        const PXR_NS::SdfPath parent = candidate.GetPath().GetParentPath();
                        bool underMatch = (parent == target);
                        if (lookParent != root) {
                            const PXR_NS::SdfPathVector parents = matchesOf(lookParent);
                            underMatch = std::binary_search(parents.begin(), parents.end(), parent);
                        }
                        if (!underMatch) {
                            continue;
                        }
                    }
                    matches.push_back(candidate.GetPath());
                }
            }
            std::sort(matches.begin(), matches.end());
            resolved[lookPrim] = matches;

            return matches;
        };
        for (const PXR_NS::SdfPath& lookPrim : lookPrims) {
            const PXR_NS::SdfPathVector matches = matchesOf(lookPrim);
            if (matches.empty() && (unloaded > 0)) {
                noteFinding(&report.unsearched, &report.unsearchedCount, LookNameMiss { lookPrim, target });
            } else if (matches.empty()) {
                noteFinding(&report.unmatched, &report.unmatchedCount, LookNameMiss { lookPrim, target });
            } else if (matches.size() > 1) {
                noteFinding(&report.ambiguous, &report.ambiguousCount, LookNameAmbiguity { lookPrim, target, matches });
            }
            // One prim takes one look prim's bindings, the first in path order: with several, direct
            // bindings and collection bindings would each settle on a different one.
            PXR_NS::SdfPathVector kept;
            for (const PXR_NS::SdfPath& match : matches) {
                PXR_NS::SdfPathVector& claim = claimed[match];
                claim.push_back(lookPrim);
                if (claim.size() == 1) {
                    kept.push_back(match);
                }
            }
            named[lookPrim] = kept;
        }
    }
    for (const std::pair<const PXR_NS::SdfPath, PXR_NS::SdfPathVector>& claim : claimed) {
        if (claim.second.size() > 1) {
            noteFinding(&report.shared, &report.sharedCount, LookNameShare { claim.first, claim.second });
        }
    }

    return report;
}

QStringList
describeNameMatches(const LookNameReport& report)
{
    QStringList lines;
    const auto pathName = [](const PXR_NS::SdfPath& path) {
        return QString::fromStdString(path.GetString());
    };
    const auto more = [](const QStringList& named, std::size_t total) {
        QString list = named.join(QLatin1String("; "));
        const std::size_t shown = static_cast<std::size_t>(named.size());
        if (total > shown) {
            list = EffectInstance::tr("%1 and %2 more").arg(list).arg(static_cast<qulonglong>(total - shown));
        }

        return list;
    };

    if (report.ambiguousCount > 0) {
        QStringList named;
        for (const LookNameAmbiguity& ambiguity : report.ambiguous) {
            named += EffectInstance::tr("%1 under %2 matches %3")
                         .arg(pathName(ambiguity.lookPrim), pathName(ambiguity.target), namePaths(ambiguity.matches, ambiguity.matches.size()));
        }
        lines += EffectInstance::tr("These look prims match several prims by name, and bind all of them: %1").arg(more(named, report.ambiguousCount));
    }
    if (report.sharedCount > 0) {
        QStringList named;
        for (const LookNameShare& share : report.shared) {
            if (share.lookPrims.empty()) {
                continue;
            }
            const std::vector<PXR_NS::SdfPath> losers(share.lookPrims.begin() + 1, share.lookPrims.end());
            named += EffectInstance::tr("%1 takes the bindings of %2, not those of %3")
                         .arg(pathName(share.prim), pathName(share.lookPrims.front()), namePaths(losers, losers.size()));
        }
        lines += EffectInstance::tr("Several look prims match these prims by name, and each prim takes only the first one's bindings: %1").arg(more(named, report.sharedCount));
    }
    if (report.unmatchedCount > 0) {
        QStringList named;
        for (const LookNameMiss& miss : report.unmatched) {
            named += EffectInstance::tr("%1 under %2").arg(pathName(miss.lookPrim), pathName(miss.target));
        }
        lines += EffectInstance::tr("These look prims match no prim by name, so their bindings bind nothing: %1").arg(more(named, report.unmatchedCount));
    }
    if (report.unsearchedCount > 0) {
        QStringList named;
        for (const LookNameMiss& miss : report.unsearched) {
            named += EffectInstance::tr("%1 under %2").arg(pathName(miss.lookPrim), pathName(miss.target));
        }
        lines += EffectInstance::tr("%1 prims under the targets have payloads that are not loaded and were not searched by name. These look prims match no loaded prim and may match inside them: %2")
                     .arg(static_cast<qulonglong>(report.unloadedCount))
                     .arg(more(named, report.unsearchedCount));
    } else if (report.unloadedCount > 0) {
        lines += EffectInstance::tr("%1 prims under the targets have payloads that are not loaded, so the prims inside them were not matched by name.")
                     .arg(static_cast<qulonglong>(report.unloadedCount));
    }

    return lines;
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
    ComposedCopy::AbortPoll poll(options.aborted);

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
    const LookShading shading = lookShading(look, mapping);
    const bool byName = (mapping.matchBy == eLookMatchName) && !mapping.targets.empty();
    const LookNames noNames;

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
        const LookNames* named = nullptr;
        if (byName) {
            const std::map<PXR_NS::SdfPath, LookNames>::const_iterator names = mapping.named.find(target);
            named = (names != mapping.named.end()) ? &names->second : &noNames;
        }
        const auto place = [&mapping, &shading, &target, named](const PXR_NS::SdfPath& path) {
            return placePath(path, mapping, shading, target, named);
        };
        // A prim bound by several look bindings resolves to one of them; any of those is the look winning.
        std::map<std::pair<PXR_NS::SdfPath, PXR_NS::TfToken>, std::set<PXR_NS::SdfPath>> lookMaterials;
        std::vector<std::pair<PXR_NS::SdfPath, const BoundPrim*>> placed;
        for (const BoundPrim& entry : bound) {
            const PXR_NS::SdfPathVector materialPaths = entry.material.IsEmpty() ? PXR_NS::SdfPathVector() : place(entry.material);
            for (const PXR_NS::SdfPath& path : place(entry.prim)) {
                placed.push_back(std::make_pair(path, &entry));
                lookMaterials[std::make_pair(path, entry.purpose)].insert(materialPaths.begin(), materialPaths.end());
            }
        }
        std::set<std::pair<PXR_NS::SdfPath, PXR_NS::TfToken>> checked;
        for (const std::pair<PXR_NS::SdfPath, const BoundPrim*>& at : placed) {
            if (poll()) {
                report.aborted = true;

                return report;
            }
            const PXR_NS::SdfPath& path = at.first;
            const BoundPrim& entry = *at.second;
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
            const std::pair<PXR_NS::SdfPath, PXR_NS::TfToken> key(path, entry.purpose);
            if (entry.material.IsEmpty() || !checked.insert(key).second) {
                continue;
            }
            const PXR_NS::SdfPath resolved = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(entry.purpose).GetPath();
            const std::set<PXR_NS::SdfPath>& authored = lookMaterials[key];
            if (!authored.count(resolved)) {
                const PXR_NS::SdfPathVector material = place(entry.material);
                noteFinding(&report.overriddenBindings, &report.overriddenCount, LookOverriddenBinding { path, entry.purpose, material.empty() ? entry.material : material.front(), resolved });
            }
        }
    }

    return report;
}
} // namespace SceneLook

NATRON_NAMESPACE_EXIT
