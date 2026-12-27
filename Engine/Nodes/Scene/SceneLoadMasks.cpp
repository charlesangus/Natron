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

#include "SceneOps.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/variantSets.h>

#include "Engine/Node.h"

NATRON_NAMESPACE_ENTER

namespace SceneOps {

namespace {
    // The identifier tag of the anonymous layers stages author their fallbacks in (SceneStage,
    // compose()).
    const char* const kFallbackLayerTag = "natron-scene-fallbacks";

    const PXR_NS::TfToken&
    fallbackLayerKey()
    {
        static const PXR_NS::TfToken key("natronVariantFallbacks");

        return key;
    }

    // Variant selections can bring in prims with variant sets of their own, each needing another
    // walk; a cycle of selections that keep changing each other must not loop forever.
    const int kMaxFallbackPasses = 32;

    PXR_NS::SdfPathVector
    outermostRoots(PXR_NS::SdfPathVector roots)
    {
        std::sort(roots.begin(), roots.end());
        PXR_NS::SdfPathVector outermost;
        for (const PXR_NS::SdfPath& root : roots) {
            if (root.IsEmpty() || !root.IsAbsolutePath()) {
                continue;
            }
            if (root.IsAbsoluteRootPath()) {
                return PXR_NS::SdfPathVector(1, root);
            }
            const bool covered = std::any_of(outermost.begin(), outermost.end(), [&root](const PXR_NS::SdfPath& kept) {
                return root.HasPrefix(kept);
            });
            if (!covered) {
                outermost.push_back(root);
            }
        }

        return outermost;
    }

    bool
    isUnderAny(const PXR_NS::SdfPath& path,
               const PXR_NS::SdfPathVector& roots)
    {
        return std::any_of(roots.begin(), roots.end(), [&path](const PXR_NS::SdfPath& root) {
            return path.HasPrefix(root);
        });
    }

    // Reads the prim stack instead of the composed selection, so a selection layer authored
    // itself does not hide one made elsewhere. An empty selection blocks a variant set on purpose
    // and counts too.
    bool
    selectedElsewhere(const PXR_NS::UsdPrim& prim,
                      const PXR_NS::SdfLayerRefPtr& layer,
                      const std::string& variantSet)
    {
        for (const PXR_NS::SdfPrimSpecHandle& spec : prim.GetPrimStack()) {
            if (!spec || (get_pointer(spec->GetLayer()) == get_pointer(layer)) || isFallbackLayer(spec->GetLayer())) {
                continue;
            }
            const PXR_NS::SdfVariantSelectionProxy selections = spec->GetVariantSelections();
            if (selections.find(variantSet) != selections.end()) {
                return true;
            }
        }

        return false;
    }

    // The fallback selections the prims at or below roots want now, and every prim visited.
    void
    collectWanted(const PXR_NS::UsdStageRefPtr& stage,
                  const PXR_NS::SdfLayerRefPtr& layer,
                  const SceneLoadSet::VariantFallbacks& fallbacks,
                  const PXR_NS::SdfPathVector& roots,
                  VariantFallbackSelections* wanted,
                  std::set<PXR_NS::SdfPath>* visited)
    {
        // Unloaded prims count: their variant sets are composed, and may pick their payload.
        const PXR_NS::Usd_PrimFlagsPredicate predicate = PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract;

        for (const PXR_NS::SdfPath& root : roots) {
            const PXR_NS::UsdPrim start = root.IsAbsoluteRootPath() ? stage->GetPseudoRoot() : stage->GetPrimAtPath(root);
            if (!start || start.IsInstanceProxy()) {
                continue;
            }
            for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(start, predicate)) {
                if (prim.IsPseudoRoot()) {
                    continue;
                }
                visited->insert(prim.GetPath());
                if (fallbacks.empty() || !prim.HasVariantSets()) {
                    continue;
                }
                const PXR_NS::UsdVariantSets variantSets = prim.GetVariantSets();
                for (const std::string& setName : variantSets.GetNames()) {
                    const SceneLoadSet::VariantFallbacks::const_iterator fallback = fallbacks.find(setName);
                    if ((fallback == fallbacks.end()) || selectedElsewhere(prim, layer, setName)) {
                        continue;
                    }
                    const std::vector<std::string> variants = variantSets.GetVariantSet(setName).GetVariantNames();
                    for (const std::string& selection : fallback->second) {
                        if (std::find(variants.begin(), variants.end(), selection) != variants.end()) {
                            (*wanted)[prim.GetPath()][setName] = selection;
                            break;
                        }
                    }
                }
            }
        }
    }
} // anon namespace

bool
isFallbackLayer(const PXR_NS::SdfLayerHandle& layer)
{
    if (!layer) {
        return false;
    }
    if (layer->IsAnonymous() && (layer->GetIdentifier().find(kFallbackLayerTag) != std::string::npos)) {
        return true;
    }
    PXR_NS::VtValue tagged;

    return layer->HasFieldDictKey(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::SdfFieldKeys->CustomLayerData, fallbackLayerKey(), &tagged)
        && tagged.IsHolding<bool>() && tagged.UncheckedGet<bool>();
}

void
markFallbackLayer(const PXR_NS::SdfLayerHandle& layer)
{
    if (!layer) {
        return;
    }
    PXR_NS::VtDictionary customData = layer->GetCustomLayerData();
    customData[fallbackLayerKey().GetString()] = PXR_NS::VtValue(true);
    layer->SetCustomLayerData(customData);
}

PXR_NS::UsdStagePopulationMask
toPopulationMask(const SceneLoadSet* loadSet)
{
    if (!loadSet || !loadSet->hasPopulationMask()) {
        return PXR_NS::UsdStagePopulationMask::All();
    }
    PXR_NS::UsdStagePopulationMask mask;
    for (const std::string& path : loadSet->getPopulationPaths()) {
        if (!PXR_NS::SdfPath::IsValidPathString(path)) {
            continue;
        }
        const PXR_NS::SdfPath prim(path);
        if (prim.IsAbsolutePath() && (prim.IsAbsoluteRootPath() || prim.IsPrimPath())) {
            mask.Add(prim);
        }
    }

    return mask;
}

std::vector<std::string>
toMuteList(const SceneLoadSet* loadSet)
{
    return loadSet ? loadSet->getMutedLayers() : std::vector<std::string>();
}

bool
applyVariantFallbacks(const PXR_NS::UsdStageRefPtr& stage,
                      const PXR_NS::SdfLayerRefPtr& layer,
                      const SceneLoadSet::VariantFallbacks& fallbacks,
                      const PXR_NS::SdfPathVector& roots,
                      VariantFallbackSelections* authored)
{
    if (!stage || !layer || !authored) {
        return false;
    }

    bool changed = false;
    PXR_NS::SdfPathVector pending = outermostRoots(roots);
    for (int pass = 0; (pass < kMaxFallbackPasses) && !pending.empty(); ++pass) {
        VariantFallbackSelections wanted;
        std::set<PXR_NS::SdfPath> visited;
        collectWanted(stage, layer, fallbacks, pending, &wanted, &visited);

        std::vector<std::pair<PXR_NS::SdfPath, std::pair<std::string, std::string>>> toAuthor;
        std::vector<std::pair<PXR_NS::SdfPath, std::string>> toWithdraw;
        for (const std::pair<const PXR_NS::SdfPath, std::map<std::string, std::string>>& prim : *authored) {
            if (!isUnderAny(prim.first, pending)) {
                continue;
            }
            const VariantFallbackSelections::const_iterator want = wanted.find(prim.first);
            for (const std::pair<const std::string, std::string>& selection : prim.second) {
                const bool kept = (want != wanted.end()) && (want->second.count(selection.first) > 0);
                if (!kept) {
                    toWithdraw.push_back(std::make_pair(prim.first, selection.first));
                }
            }
        }
        for (const std::pair<const PXR_NS::SdfPath, std::map<std::string, std::string>>& prim : wanted) {
            const VariantFallbackSelections::const_iterator had = authored->find(prim.first);
            for (const std::pair<const std::string, std::string>& selection : prim.second) {
                bool same = false;
                if (had != authored->end()) {
                    const std::map<std::string, std::string>::const_iterator previous = had->second.find(selection.first);
                    same = (previous != had->second.end()) && (previous->second == selection.second);
                }
                if (!same) {
                    toAuthor.push_back(std::make_pair(prim.first, selection));
                }
            }
        }
        if (toAuthor.empty() && toWithdraw.empty()) {
            break;
        }

        PXR_NS::SdfPathVector touched;
        {
            PXR_NS::SdfChangeBlock block;
            for (const std::pair<PXR_NS::SdfPath, std::string>& withdrawal : toWithdraw) {
                const PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(withdrawal.first);
                if (spec) {
                    spec->SetVariantSelection(withdrawal.second, std::string());
                }
                std::map<std::string, std::string>& selections = (*authored)[withdrawal.first];
                selections.erase(withdrawal.second);
                if (selections.empty()) {
                    authored->erase(withdrawal.first);
                }
                touched.push_back(withdrawal.first);
            }
            for (const std::pair<PXR_NS::SdfPath, std::pair<std::string, std::string>>& authoring : toAuthor) {
                const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(layer, authoring.first);
                if (!spec) {
                    continue;
                }
                spec->SetVariantSelection(authoring.second.first, authoring.second.second);
                (*authored)[authoring.first][authoring.second.first] = authoring.second.second;
                touched.push_back(authoring.first);
            }
            // Deepest first, so a parent left with only an emptied child is removed too.
            std::sort(toWithdraw.begin(), toWithdraw.end());
            for (std::size_t i = toWithdraw.size(); i > 0; --i) {
                const PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(toWithdraw[i - 1].first);
                if (spec && (authored->find(toWithdraw[i - 1].first) == authored->end())) {
                    layer->RemovePrimIfInert(spec);
                }
            }
        }
        changed = true;
        pending = outermostRoots(touched);
    }

    return changed;
} // applyVariantFallbacks

std::vector<std::string>
getMutableLayers(const PXR_NS::UsdStageRefPtr& stage,
                 std::vector<std::string>* owners)
{
    std::vector<std::string> identifiers;
    if (owners) {
        owners->clear();
    }
    if (!stage) {
        return identifiers;
    }

    const PXR_NS::SdfLayerHandle session = stage->GetSessionLayer();
    std::map<std::string, PXR_NS::SdfLayerHandle> found;
    for (const PXR_NS::SdfLayerHandle& layer : stage->GetUsedLayers(true)) {
        if (!layer || layer->IsAnonymous() || (layer == session)) {
            continue;
        }
        found.insert(std::make_pair(layer->GetIdentifier(), layer));
    }
    for (const std::pair<const std::string, PXR_NS::SdfLayerHandle>& layer : found) {
        identifiers.push_back(layer.first);
        if (owners) {
            const NodePtr owner = getLayerOwner(layer.second);
            owners->push_back(owner ? owner->getFullyQualifiedName() : std::string());
        }
    }

    return identifiers;
}

std::vector<std::string>
getVariantSetNames(const PXR_NS::UsdStageRefPtr& stage,
                   const std::function<bool()>& cancelled)
{
    std::set<std::string> names;
    if (!stage) {
        return std::vector<std::string>();
    }

    // Checking the flag on every prim would cost more than reading the prim on a large stage.
    const std::size_t kPrimsPerCancelCheck = 256;
    std::size_t visited = 0;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (cancelled && ((++visited % kPrimsPerCancelCheck) == 0) && cancelled()) {
            break;
        }
        if (!prim.HasVariantSets()) {
            continue;
        }
        for (const std::string& name : prim.GetVariantSets().GetNames()) {
            names.insert(name);
        }
    }

    return std::vector<std::string>(names.begin(), names.end());
}

} // namespace SceneOps

NATRON_NAMESPACE_EXIT
