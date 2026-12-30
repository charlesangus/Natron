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

#include "SceneComponent.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>

#include "Engine/EffectInstance.h"
#include "Engine/Nodes/Scene/SceneComposedCopy.h"
#include "Engine/Nodes/Scene/SceneLook.h"
#include "Engine/Nodes/Scene/SceneOps.h"

#include <pxr/usd/sdf/copyUtils.h>
#include <pxr/usd/sdf/variantSetSpec.h>
#include <pxr/usd/sdf/variantSpec.h>
#include <pxr/usd/usdGeom/modelAPI.h>

NATRON_NAMESPACE_ENTER

namespace {
typedef std::map<std::string, std::set<std::string>> VariantMap;

const PXR_NS::SdfPath&
workingRoot()
{
    static const PXR_NS::SdfPath path = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(kComponentWorkingRoot));

    return path;
}

bool
fail(std::string* errorMessage,
     const QString& message)
{
    if (errorMessage) {
        *errorMessage = message.toStdString();
    }

    return false;
}

QString
fromStd(const std::string& s)
{
    return QString::fromStdString(s);
}

// Every variant of every variant set on spec, its variants' own nested sets included.
void
collectVariants(const PXR_NS::SdfPrimSpecHandle& spec,
                VariantMap* variants)
{
    if (!spec) {
        return;
    }
    for (const auto& entry : spec->GetVariantSets()) {
        const PXR_NS::SdfVariantSetSpecHandle set = entry.second;
        for (const PXR_NS::SdfVariantSpecHandle& variant : set->GetVariantList()) {
            (*variants)[set->GetName()].insert(variant->GetName());
            collectVariants(variant->GetPrimSpec(), variants);
        }
    }
}

VariantMap
variantsAtWorkingRoot(const PXR_NS::SdfLayerHandle& layer)
{
    VariantMap variants;

    if (layer) {
        collectVariants(layer->GetPrimAtPath(workingRoot()), &variants);
    }

    return variants;
}

// Copies of a path into a variant keep the variant's selection out of the paths they hold, as
// paths authored inside a variant name the prim's namespace without it.
void
stripVariantSelections(const PXR_NS::SdfLayerHandle& layer,
                       const PXR_NS::SdfPath& root)
{
    std::vector<PXR_NS::SdfPath> properties;

    layer->Traverse(root, [&properties](const PXR_NS::SdfPath& path) {
        if (path.IsPropertyPath()) {
            properties.push_back(path);
        }
    });
    const auto strip = [](const PXR_NS::SdfPath& path) -> std::optional<PXR_NS::SdfPath> {
        return path.ContainsPrimVariantSelection() ? path.StripAllVariantSelections() : path;
    };
    for (const PXR_NS::SdfPath& path : properties) {
        if (const PXR_NS::SdfRelationshipSpecHandle relationship = layer->GetRelationshipAtPath(path)) {
            relationship->GetTargetPathList().ModifyItemEdits(strip);
        } else if (const PXR_NS::SdfAttributeSpecHandle attribute = layer->GetAttributeAtPath(path)) {
            attribute->GetConnectionPathList().ModifyItemEdits(strip);
        }
    }
}

// A spec that only exists, with nothing authored on it or below it.
bool
isEmptySpec(const PXR_NS::SdfPrimSpecHandle& spec)
{
    if (!spec->GetNameChildren().empty() || !spec->GetProperties().empty() || !spec->GetVariantSets().empty()) {
        return false;
    }
    for (const PXR_NS::TfToken& key : spec->ListInfoKeys()) {
        if (key != PXR_NS::SdfFieldKeys->Specifier) {
            return false;
        }
    }

    return true;
}

/**
 * @brief A copy of source holding only its working root, as source authors it or as an over,
 * with the working root as default prim and the default selections of the variant sets it has.
 **/
PXR_NS::SdfLayerRefPtr
partLayer(const PXR_NS::SdfLayerRefPtr& source,
          const std::string& tag,
          double timeCodesPerSecond,
          const std::vector<std::pair<std::string, std::string>>& defaultVariants)
{
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(tag);

    if (!layer) {
        return layer;
    }
    if (source) {
        layer->TransferContent(source);
    }
    std::vector<PXR_NS::SdfPrimSpecHandle> outside;
    for (const PXR_NS::SdfPrimSpecHandle& root : layer->GetRootPrims()) {
        if (root->GetName() != kComponentWorkingRoot) {
            outside.push_back(root);
        }
    }
    for (const PXR_NS::SdfPrimSpecHandle& root : outside) {
        layer->RemoveRootPrim(root);
    }
    PXR_NS::SdfPrimSpecHandle asset = layer->GetPrimAtPath(workingRoot());
    if (!asset) {
        asset = PXR_NS::SdfCreatePrimInLayer(layer, workingRoot());
        if (!asset) {
            return PXR_NS::SdfLayerRefPtr();
        }
    }
    if (!layer->HasTimeCodesPerSecond()) {
        layer->SetTimeCodesPerSecond(timeCodesPerSecond);
    }
    layer->SetDefaultPrim(PXR_NS::TfToken(kComponentWorkingRoot));
    const VariantMap variants = variantsAtWorkingRoot(layer);
    for (const std::pair<std::string, std::string>& selection : defaultVariants) {
        if (variants.count(selection.first) != 0) {
            asset->SetVariantSelection(selection.first, selection.second);
        }
    }

    return layer;
} // partLayer

// The element-wise union of two extents hints, trailing empty ranges dropped as
// UsdGeomModelAPI::ComputeExtentsHint() drops them.
PXR_NS::VtVec3fArray
uniteExtentsHints(const PXR_NS::VtVec3fArray& a,
                  const PXR_NS::VtVec3fArray& b)
{
    const std::size_t pairs = std::max(a.size(), b.size()) / 2;
    std::vector<PXR_NS::GfRange3d> ranges(pairs);

    for (const PXR_NS::VtVec3fArray* hint : { &a, &b }) {
        for (std::size_t i = 0; (i + 1) < hint->size(); i += 2) {
            const PXR_NS::GfRange3d range { PXR_NS::GfVec3d((*hint)[i]), PXR_NS::GfVec3d((*hint)[i + 1]) };
            if (!range.IsEmpty()) {
                ranges[i / 2].UnionWith(range);
            }
        }
    }
    while ((ranges.size() > 1) && ranges.back().IsEmpty()) {
        ranges.pop_back();
    }
    if (ranges.empty()) {
        ranges.emplace_back();
    }
    PXR_NS::VtVec3fArray united;
    for (const PXR_NS::GfRange3d& range : ranges) {
        united.push_back(PXR_NS::GfVec3f(range.GetMin()));
        united.push_back(PXR_NS::GfVec3f(range.GetMax()));
    }

    return united;
}

QString
partLabel(SceneComponentPart::Part part)
{
    switch (part) {
    case SceneComponentPart::eComponentPartGeometry:
        return EffectInstance::tr("geometry");
    case SceneComponentPart::eComponentPartMaterial:
        return EffectInstance::tr("material");
    case SceneComponentPart::eComponentPartNone:
        break;
    }

    return EffectInstance::tr("extra");
}

void
checkVariantNames(const std::vector<SceneLayerEntry>& entries,
                  std::vector<ComponentFinding>* findings)
{
    std::map<std::pair<std::string, std::string>, const SceneLayerEntry*> seen;

    for (const SceneLayerEntry& entry : entries) {
        const SceneComponentPart& part = entry.componentPart;
        if (part.variantSet.empty() || part.variantName.empty()) {
            continue;
        }
        std::string whyNot;
        if (!PXR_NS::SdfSchema::IsValidVariantIdentifier(part.variantSet).IsAllowed(&whyNot)) {
            findings->push_back(ComponentFinding { true, EffectInstance::tr("%1 authors the variant set \"%2\", which is not a valid variant set name: %3").arg(fromStd(entry.authorName)).arg(fromStd(part.variantSet)).arg(fromStd(whyNot)) });
            continue;
        }
        if (!PXR_NS::SdfSchema::IsValidVariantIdentifier(part.variantName).IsAllowed(&whyNot)) {
            findings->push_back(ComponentFinding { true, EffectInstance::tr("%1 authors the variant \"%2\", which is not a valid variant name: %3").arg(fromStd(entry.authorName)).arg(fromStd(part.variantName)).arg(fromStd(whyNot)) });
            continue;
        }
        const std::pair<std::string, std::string> key(part.variantSet, part.variantName);
        const std::map<std::pair<std::string, std::string>, const SceneLayerEntry*>::const_iterator first = seen.find(key);
        if (first == seen.end()) {
            seen[key] = &entry;
            continue;
        }
        findings->push_back(ComponentFinding { true, EffectInstance::tr("%1 and %2 both author the %3 variant \"%4\" of the variant set \"%5\".").arg(fromStd(first->second->authorName)).arg(fromStd(entry.authorName)).arg(partLabel(part.part)).arg(fromStd(part.variantName)).arg(fromStd(part.variantSet)) });
    }
} // checkVariantNames
} // anonymous namespace

namespace SceneComponent {
bool
copyComposedRoots(const PXR_NS::UsdStageRefPtr& stage,
                  const PXR_NS::SdfPath& scope,
                  const PXR_NS::SdfLayerHandle& layer,
                  const ComponentCopyOptions& options,
                  ComponentCopyReport* report,
                  std::string* errorMessage)
{
    ComponentCopyReport localReport;

    if (!report) {
        report = &localReport;
    }
    if (!stage || !layer) {
        return fail(errorMessage, EffectInstance::tr("USD could not copy the scene: there is no stage to read or layer to write."));
    }
    if (!scope.IsAbsolutePath() || !scope.IsPrimPath() || scope.ContainsPrimVariantSelection()) {
        return fail(errorMessage, EffectInstance::tr("\"%1\" is not an absolute prim path.").arg(fromStd(scope.GetString())));
    }
    const PXR_NS::Usd_PrimFlagsConjunction predicate = PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract;
    std::vector<PXR_NS::UsdPrim> roots;
    for (const PXR_NS::UsdPrim& root : stage->GetPseudoRoot().GetFilteredChildren(predicate)) {
        roots.push_back(root);
    }

    ComposedCopy::Copier copier(layer);
    // A root that the scope lies under moves first: the later moves' sources are then never
    // under an earlier move's destination, as membership expressions require.
    std::vector<PXR_NS::UsdPrim> moveOrder(roots);
    std::stable_partition(moveOrder.begin(), moveOrder.end(), [&scope](const PXR_NS::UsdPrim& root) {
        return scope.HasPrefix(root.GetPath());
    });
    for (const PXR_NS::UsdPrim& root : moveOrder) {
        copier.addMove(root.GetPath(), scope.AppendChild(root.GetName()));
    }

    PXR_NS::SdfChangeBlock changes;
    if (!layer->HasTimeCodesPerSecond()) {
        layer->SetTimeCodesPerSecond(stage->GetTimeCodesPerSecond());
    }
    for (PXR_NS::SdfPath ancestor : scope.GetPrefixes()) {
        PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(ancestor);
        if (!spec) {
            spec = PXR_NS::SdfCreatePrimInLayer(layer, ancestor);
        }
        if (!spec) {
            return fail(errorMessage, EffectInstance::tr("USD could not author %1.").arg(fromStd(ancestor.GetString())));
        }
        if (spec->GetSpecifier() == PXR_NS::SdfSpecifierOver) {
            spec->SetSpecifier(PXR_NS::SdfSpecifierDef);
        }
    }

    ComposedCopy::AbortPoll poll(options.aborted);
    for (const PXR_NS::UsdPrim& root : roots) {
        const PXR_NS::UsdPrimRange range(root, PXR_NS::UsdTraverseInstanceProxies(predicate));
        for (PXR_NS::UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
            const PXR_NS::UsdPrim& prim = *it;
            if (poll()) {
                return fail(errorMessage, EffectInstance::tr("The copy was cancelled."));
            }
            const PXR_NS::SdfPath path = copier.remap(prim.GetPath());
            if (!copier.copyPrim(prim, path)) {
                return fail(errorMessage, EffectInstance::tr("USD could not author %1.").arg(fromStd(copier.failedPath().GetString())));
            }
            if (prim.IsInstance()) {
                report->instances.push_back(prim.GetPath());
            }
            if (!prim.IsLoaded()) {
                report->unloadedPayloads.push_back(prim.GetPath());
                it.PruneChildren();
            }
            PXR_NS::TfToken kind;
            if (options.clearModelKinds && PXR_NS::UsdModelAPI(prim).GetKind(&kind) && !kind.IsEmpty() && PXR_NS::KindRegistry::IsA(kind, PXR_NS::KindTokens->model)) {
                layer->GetPrimAtPath(path)->SetInfo(PXR_NS::SdfFieldKeys->Kind, PXR_NS::VtValue(PXR_NS::TfToken()));
                report->clearedKinds.push_back(prim.GetPath());
            }
        }
        report->roots.push_back(copier.remap(root.GetPath()));
    }

    return true;
} // copyComposedRoots

bool
authorVariant(const PXR_NS::SdfLayerHandle& layer,
              const PXR_NS::SdfPath& prim,
              const std::string& set,
              const std::string& name,
              const PXR_NS::SdfLayerHandle& src,
              const PXR_NS::SdfPath& srcPath,
              std::string* errorMessage)
{
    std::string whyNot;

    if (!PXR_NS::SdfSchema::IsValidVariantIdentifier(set).IsAllowed(&whyNot)) {
        return fail(errorMessage, EffectInstance::tr("\"%1\" is not a valid variant set name: %2").arg(fromStd(set)).arg(fromStd(whyNot)));
    }
    if (!PXR_NS::SdfSchema::IsValidVariantIdentifier(name).IsAllowed(&whyNot)) {
        return fail(errorMessage, EffectInstance::tr("\"%1\" is not a valid variant name: %2").arg(fromStd(name)).arg(fromStd(whyNot)));
    }
    if (!layer || !src) {
        return fail(errorMessage, EffectInstance::tr("USD could not author the variant: there is no layer to read or write."));
    }
    if (!prim.IsAbsolutePath() || !prim.IsPrimOrPrimVariantSelectionPath()) {
        return fail(errorMessage, EffectInstance::tr("\"%1\" is not an absolute prim path.").arg(fromStd(prim.GetString())));
    }
    const PXR_NS::SdfPrimSpecHandle source = src->GetPrimAtPath(srcPath);
    if (!source) {
        return fail(errorMessage, EffectInstance::tr("The layer holds no prim at %1.").arg(fromStd(srcPath.GetString())));
    }

    PXR_NS::SdfChangeBlock changes;
    if (!layer->GetPrimAtPath(prim)) {
        const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(layer, prim);
        if (!spec) {
            return fail(errorMessage, EffectInstance::tr("USD could not author %1.").arg(fromStd(prim.GetString())));
        }
        // A variant spec carries no specifier or type; its owning prim does.
        const PXR_NS::SdfPrimSpecHandle owner = srcPath.IsPrimVariantSelectionPath() ? src->GetPrimAtPath(srcPath.GetPrimPath()) : source;
        if (owner) {
            spec->SetSpecifier(owner->GetSpecifier());
            if (!owner->GetTypeName().IsEmpty()) {
                spec->SetTypeName(owner->GetTypeName().GetString());
            }
        } else {
            spec->SetSpecifier(PXR_NS::SdfSpecifierDef);
        }
    }
    if (!PXR_NS::SdfCreateVariantInLayer(layer, prim, set, name)) {
        return fail(errorMessage, EffectInstance::tr("USD could not author the variant \"%1\" of the variant set \"%2\" on %3.").arg(fromStd(name)).arg(fromStd(set)).arg(fromStd(prim.GetString())));
    }
    const PXR_NS::SdfPath variantPath = prim.AppendVariantSelection(set, name);
    if (!PXR_NS::SdfCopySpec(src, srcPath, layer, variantPath)) {
        return fail(errorMessage, EffectInstance::tr("USD could not copy %1 into the variant \"%2\" of the variant set \"%3\".").arg(fromStd(srcPath.GetString())).arg(fromStd(name)).arg(fromStd(set)));
    }
    stripVariantSelections(layer, variantPath);

    return true;
} // authorVariant

PXR_NS::SdfLayerRefPtr
flattenEntries(const std::vector<SceneLayerEntry>& entries)
{
    std::vector<std::string> sublayers;
    double timeCodesPerSecond = 0.;

    for (std::vector<SceneLayerEntry>::const_reverse_iterator it = entries.rbegin(); it != entries.rend(); ++it) {
        if (!it->layer) {
            continue;
        }
        sublayers.push_back(it->layer->GetIdentifier());
        if ((timeCodesPerSecond == 0.) && it->layer->HasTimeCodesPerSecond()) {
            timeCodesPerSecond = it->layer->GetTimeCodesPerSecond();
        }
    }
    if (sublayers.empty()) {
        return PXR_NS::SdfLayerRefPtr();
    }
    const PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("natron-component-root");
    if (timeCodesPerSecond > 0.) {
        root->SetTimeCodesPerSecond(timeCodesPerSecond);
    }
    root->SetSubLayerPaths(sublayers);
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(root, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadNone);
    if (!stage) {
        return PXR_NS::SdfLayerRefPtr();
    }

    // The scene nodes' layers author anchored asset paths and arcs to session layers, kept as
    // they are; a file's are resolved against the file.
    const PXR_NS::SdfLayerRefPtr flat = PXR_NS::UsdUtilsFlattenLayerStack(stage, [](const PXR_NS::SdfLayerHandle& sourceLayer, const std::string& assetPath) {
        if (sourceLayer && !SceneOps::isSessionLayer(sourceLayer)) {
            return PXR_NS::UsdUtilsFlattenLayerStackResolveAssetPath(sourceLayer, assetPath);
        }

        return assetPath; }, "natron-component");
    if (flat && (timeCodesPerSecond > 0.)) {
        flat->SetTimeCodesPerSecond(timeCodesPerSecond);
    }

    return flat;
} // flattenEntries

ComponentPartEntries
sortEntries(const std::vector<SceneLayerEntry>& entries)
{
    ComponentPartEntries sorted;

    for (const SceneLayerEntry& entry : entries) {
        if (entry.context) {
            continue;
        }
        switch (entry.componentPart.part) {
        case SceneComponentPart::eComponentPartGeometry:
            sorted.geometry.push_back(entry);
            break;
        case SceneComponentPart::eComponentPartMaterial:
            sorted.material.push_back(entry);
            break;
        case SceneComponentPart::eComponentPartNone:
            sorted.extra.push_back(entry);
            break;
        }
    }

    return sorted;
}

ComponentParts
flattenParts(const ComponentPartEntries& entries)
{
    ComponentParts parts;

    parts.geometry = flattenEntries(entries.geometry);
    parts.material = flattenEntries(entries.material);
    parts.extra = flattenEntries(entries.extra);

    return parts;
}

ComponentLayers
assembleComponent(const ComponentParts& parts,
                  const ComponentOptions& options,
                  std::string* errorMessage)
{
    const std::string& name = options.name;

    if (!PXR_NS::SdfPath::IsValidIdentifier(name) || (name == kComponentClassScope)) {
        fail(errorMessage, EffectInstance::tr("\"%1\" is not a valid root prim name.").arg(fromStd(name)));

        return ComponentLayers();
    }
    if (!parts.geometry) {
        fail(errorMessage, EffectInstance::tr("The component has no geometry."));

        return ComponentLayers();
    }
    const double timeCodesPerSecond = parts.geometry->GetTimeCodesPerSecond();

    ComponentLayers layers;
    layers.geo = partLayer(parts.geometry, "component-geo", timeCodesPerSecond, options.defaultVariants);
    layers.mtl = partLayer(parts.material, "component-mtl", timeCodesPerSecond, options.defaultVariants);
    if (parts.extra) {
        layers.extra = partLayer(parts.extra, "component-extra", timeCodesPerSecond, options.defaultVariants);
        if (layers.extra && isEmptySpec(layers.extra->GetPrimAtPath(workingRoot()))) {
            layers.extra.Reset();
        }
    }
    layers.payload = PXR_NS::SdfLayer::CreateAnonymous("component-payload");
    layers.top = PXR_NS::SdfLayer::CreateAnonymous("component");
    if (!layers.geo || !layers.mtl || !layers.payload || !layers.top) {
        fail(errorMessage, EffectInstance::tr("USD could not create the component's layers."));

        return ComponentLayers();
    }

    layers.payload->SetTimeCodesPerSecond(timeCodesPerSecond);
    const PXR_NS::SdfPrimSpecHandle asset = PXR_NS::SdfCreatePrimInLayer(layers.payload, workingRoot());
    if (!asset) {
        fail(errorMessage, EffectInstance::tr("USD could not author the component's payload."));

        return ComponentLayers();
    }
    asset->SetSpecifier(PXR_NS::SdfSpecifierDef);
    std::vector<PXR_NS::SdfReference> references;
    for (const PXR_NS::SdfLayerRefPtr& part : { layers.extra, layers.mtl, layers.geo }) {
        if (part) {
            references.push_back(PXR_NS::SdfReference(part->GetIdentifier()));
        }
    }
    asset->GetReferenceList().GetPrependedItems() = references;
    layers.payload->SetDefaultPrim(PXR_NS::TfToken(kComponentWorkingRoot));

    layers.top->SetTimeCodesPerSecond(timeCodesPerSecond);
    const PXR_NS::SdfPath rootPath = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(name));
    const PXR_NS::SdfPrimSpecHandle root = PXR_NS::SdfCreatePrimInLayer(layers.top, rootPath);
    if (!root) {
        fail(errorMessage, EffectInstance::tr("USD could not author %1.").arg(fromStd(rootPath.GetString())));

        return ComponentLayers();
    }
    root->SetSpecifier(PXR_NS::SdfSpecifierDef);
    root->SetTypeName("Xform");
    root->GetPayloadList().Prepend(PXR_NS::SdfPayload(layers.payload->GetIdentifier()));
    if (options.classInherits) {
        const PXR_NS::SdfPath classPath = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(kComponentClassScope)).AppendChild(PXR_NS::TfToken(name));
        const PXR_NS::SdfPrimSpecHandle classPrim = PXR_NS::SdfCreatePrimInLayer(layers.top, classPath);
        if (!classPrim) {
            fail(errorMessage, EffectInstance::tr("USD could not author %1.").arg(fromStd(classPath.GetString())));

            return ComponentLayers();
        }
        classPrim->SetSpecifier(PXR_NS::SdfSpecifierClass);
        layers.top->GetPrimAtPath(classPath.GetParentPath())->SetSpecifier(PXR_NS::SdfSpecifierClass);
        root->GetInheritPathList().Prepend(classPath);
    }
    for (const std::pair<std::string, std::string>& selection : options.defaultVariants) {
        root->SetVariantSelection(selection.first, selection.second);
    }
    if (options.instanceable) {
        root->SetInstanceable(true);
    }
    layers.top->SetDefaultPrim(PXR_NS::TfToken(name));

    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layers.top, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadAll);
    const PXR_NS::UsdPrim rootPrim = stage ? stage->GetPrimAtPath(rootPath) : PXR_NS::UsdPrim();
    if (!rootPrim) {
        fail(errorMessage, EffectInstance::tr("USD could not compose the component."));

        return ComponentLayers();
    }
    const PXR_NS::UsdModelAPI model(rootPrim);
    model.SetKind(PXR_NS::KindTokens->component);
    model.SetAssetName(options.assetName.empty() ? name : options.assetName);
    model.SetAssetIdentifier(PXR_NS::SdfAssetPath(options.assetIdentifier.empty() ? ("./" + name + ".usd") : options.assetIdentifier));
    if (!options.assetVersion.empty()) {
        model.SetAssetVersion(options.assetVersion);
    }

    // The hint is read with the payload unloaded, so it has to cover every frame the payload
    // animates over, not only the first.
    const double first = std::min(options.firstFrame, options.lastFrame);
    const double last = std::max(options.firstFrame, options.lastFrame);
    PXR_NS::UsdGeomBBoxCache cache(PXR_NS::UsdTimeCode(first), PXR_NS::UsdGeomImageable::GetOrderedPurposeTokens());
    const PXR_NS::UsdGeomModelAPI geomModel(rootPrim);
    PXR_NS::VtVec3fArray extents;
    for (double frame = first;; frame = std::min(frame + 1., last)) {
        if (options.aborted && options.aborted()) {
            fail(errorMessage, EffectInstance::tr("The assembly was cancelled."));

            return ComponentLayers();
        }
        cache.SetTime(PXR_NS::UsdTimeCode(frame));
        extents = uniteExtentsHints(extents, geomModel.ComputeExtentsHint(cache));
        if (frame >= last) {
            break;
        }
    }
    geomModel.SetExtentsHint(extents);

    return layers;
} // assembleComponent

std::vector<ComponentFinding>
validateComponent(const ComponentPartEntries& entries,
                  const ComponentParts& parts,
                  const ComponentOptions& options)
{
    std::vector<ComponentFinding> errors;
    std::vector<ComponentFinding> warnings;

    if (entries.geometry.empty() || !parts.geometry || !parts.geometry->GetPrimAtPath(workingRoot())) {
        errors.push_back(ComponentFinding { true, EffectInstance::tr("No geometry part is upstream: connect a component geometry node.") });
    }
    checkVariantNames(entries.geometry, &errors);
    checkVariantNames(entries.material, &errors);

    VariantMap variants;
    for (const PXR_NS::SdfLayerRefPtr& part : { parts.geometry, parts.material, parts.extra }) {
        for (const VariantMap::value_type& set : variantsAtWorkingRoot(part)) {
            variants[set.first].insert(set.second.begin(), set.second.end());
        }
    }
    for (const std::pair<std::string, std::string>& selection : options.defaultVariants) {
        std::string whyNot;
        if (!PXR_NS::SdfSchema::IsValidVariantIdentifier(selection.first).IsAllowed(&whyNot) || !PXR_NS::SdfSchema::IsValidVariantIdentifier(selection.second).IsAllowed(&whyNot)) {
            errors.push_back(ComponentFinding { true, EffectInstance::tr("The default selection \"%1\" { %2 } is not a valid variant selection: %3").arg(fromStd(selection.first)).arg(fromStd(selection.second)).arg(fromStd(whyNot)) });
            continue;
        }
        const VariantMap::const_iterator set = variants.find(selection.first);
        if ((set == variants.end()) || (set->second.count(selection.second) == 0)) {
            errors.push_back(ComponentFinding { true, EffectInstance::tr("The default variant \"%1\" of the variant set \"%2\" does not exist.").arg(fromStd(selection.second)).arg(fromStd(selection.first)) });
        }
    }

    std::vector<PXR_NS::SdfPath> outside;
    for (const PXR_NS::SdfLayerRefPtr& part : { parts.geometry, parts.material, parts.extra }) {
        if (!part) {
            continue;
        }
        for (const PXR_NS::SdfPrimSpecHandle& root : part->GetRootPrims()) {
            if ((root->GetName() != kComponentWorkingRoot) && (std::find(outside.begin(), outside.end(), root->GetPath()) == outside.end())) {
                outside.push_back(root->GetPath());
            }
        }
    }
    if (!outside.empty()) {
        std::sort(outside.begin(), outside.end());
        warnings.push_back(ComponentFinding { false, EffectInstance::tr("Left out of the component, outside /%1: %2").arg(QString::fromUtf8(kComponentWorkingRoot)).arg(SceneLook::namePaths(outside, outside.size())) });
    }

    // The parts composed as the payload composes them, strongest first, under the default
    // selections.
    std::vector<std::string> sublayers;
    for (const PXR_NS::SdfLayerRefPtr& part : { parts.extra, parts.material, parts.geometry }) {
        if (part) {
            sublayers.push_back(part->GetIdentifier());
        }
    }
    if (!sublayers.empty()) {
        const PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("natron-component-check");
        root->SetSubLayerPaths(sublayers);
        const PXR_NS::SdfLayerRefPtr selections = PXR_NS::SdfLayer::CreateAnonymous("natron-component-selections");
        if (!options.defaultVariants.empty()) {
            const PXR_NS::SdfPrimSpecHandle asset = PXR_NS::SdfCreatePrimInLayer(selections, workingRoot());
            for (const std::pair<std::string, std::string>& selection : options.defaultVariants) {
                asset->SetVariantSelection(selection.first, selection.second);
            }
        }
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(root, selections, PXR_NS::UsdStage::LoadAll);
        const PXR_NS::UsdPrim asset = stage ? stage->GetPrimAtPath(workingRoot()) : PXR_NS::UsdPrim();
        std::vector<PXR_NS::SdfPath> models;
        if (asset) {
            const PXR_NS::UsdPrimRange range(asset, PXR_NS::UsdTraverseInstanceProxies(PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract));
            for (const PXR_NS::UsdPrim& prim : range) {
                PXR_NS::TfToken kind;
                if ((prim != asset) && PXR_NS::UsdModelAPI(prim).GetKind(&kind) && !kind.IsEmpty() && PXR_NS::KindRegistry::IsA(kind, PXR_NS::KindTokens->model)) {
                    models.push_back(prim.GetPath());
                }
            }
        }
        if (!models.empty()) {
            warnings.push_back(ComponentFinding { false, EffectInstance::tr("Model kinds below the component's root, where only subcomponents belong: %1").arg(SceneLook::namePaths(models, models.size())) });
        }
    }

    errors.insert(errors.end(), warnings.begin(), warnings.end());

    return errors;
} // validateComponent
} // namespace SceneComponent

NATRON_NAMESPACE_EXIT
