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

#include "InstanceExtraction.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <QString>

#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Nodes/Scene/SceneKindWalk.h"
#include "Engine/Nodes/Scene/SceneOps.h"

NATRON_NAMESPACE_ENTER

namespace InstanceExtraction {
namespace {
    typedef std::unordered_set<PXR_NS::SdfPath, PXR_NS::SdfPath::Hash> PathSet;

    const std::size_t kMaxListedRanges = 8;
    const std::size_t kPollInterval = 1024;

    QString
    toQString(const PXR_NS::SdfPath& path)
    {
        return QString::fromStdString(path.GetString());
    }

    bool
    fail(const QString& message,
         std::string* errorMessage)
    {
        *errorMessage = message.toStdString();

        return false;
    }

    // An ascending list of instances of one instancer, as ranges.
    struct IndexList {
        std::vector<InstanceSelector::IndexRange> ranges;

        void add(std::int64_t index)
        {
            if (!ranges.empty() && (ranges.back().last + 1 == index)) {
                ranges.back().last = index;
            } else {
                ranges.push_back(InstanceSelector::IndexRange { index, index });
            }
        }

        QString describe(const PXR_NS::SdfPath& instancer) const
        {
            InstanceSelector::Entry entry;
            entry.path = instancer.GetString();
            std::int64_t rest = 0;
            for (std::size_t i = 0; i < ranges.size(); ++i) {
                if (i < kMaxListedRanges) {
                    entry.ranges.push_back(ranges[i]);
                } else {
                    rest += ranges[i].last - ranges[i].first + 1;
                }
            }
            const QString text = QString::fromStdString(InstanceSelector::format(entry));

            return rest ? EffectInstance::tr("%1 and %2 more").arg(text, QString::number(rest)) : text;
        }
    };

    // Where the prims extracted from one instancer go.
    struct Destination {
        PXR_NS::SdfPath parent;
        bool parentExists = false;
        PXR_NS::GfMatrix4d parentToWorld;
        PXR_NS::GfMatrix4d worldToParent;
        bool singular = false;
    };

    // Whether matrix has no usable inverse, whatever its scale.
    bool
    isSingular(const PXR_NS::GfMatrix4d& matrix)
    {
        const double scale = matrix.GetRow3(0).GetLength() * matrix.GetRow3(1).GetLength() * matrix.GetRow3(2).GetLength();

        return !(std::abs(matrix.GetDeterminant3()) > 1e-12 * scale);
    }

    /**
     * Finds the point instancers of the stage whose prototype is, or holds, one of instancers: an
     * instancer drawn through another one is in no single place.
     **/
    bool
    checkNotPrototypes(const PXR_NS::UsdStageRefPtr& stage,
                       const std::vector<PXR_NS::SdfPath>& instancers,
                       const std::function<bool()>& aborted,
                       std::string* errorMessage)
    {
        std::unordered_map<PXR_NS::SdfPath, PXR_NS::SdfPath, PXR_NS::SdfPath::Hash> insideOf;
        for (const PXR_NS::SdfPath& instancer : instancers) {
            for (PXR_NS::SdfPath path = instancer; !path.IsEmpty() && !path.IsAbsoluteRootPath(); path = path.GetParentPath()) {
                insideOf.emplace(path, instancer);
            }
        }
        std::size_t count = 0;
        for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
            if ((++count % kPollInterval == 0) && aborted && aborted()) {
                errorMessage->clear();

                return false;
            }
            if (!prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
                continue;
            }
            PXR_NS::SdfPathVector targets;
            PXR_NS::UsdGeomPointInstancer(prim).GetPrototypesRel().GetForwardedTargets(&targets);
            for (const PXR_NS::SdfPath& target : targets) {
                const auto found = insideOf.find(target);
                if ((found != insideOf.end()) && (found->second != prim.GetPath())) {
                    return fail(EffectInstance::tr("%1 is drawn as a prototype of the point instancer %2, so its instances are in no single "
                                                   "place. Extract the instances of %2 first, then those of the copies.")
                                    .arg(toQString(found->second), toQString(prim.GetPath())),
                                errorMessage);
                }
            }
        }

        return true;
    }

    // Finds parent on stage, and adds to xforms what is to be defined down to it.
    bool
    readDestination(const PXR_NS::UsdStageRefPtr& stage,
                    const PXR_NS::SdfPath& parent,
                    PXR_NS::UsdGeomXformCache* xformCache,
                    PathSet* defined,
                    std::vector<PXR_NS::SdfPath>* xforms,
                    Destination* destination,
                    std::string* errorMessage)
    {
        destination->parent = parent;
        PXR_NS::UsdPrim deepest;
        for (const PXR_NS::SdfPath& path : parent.GetPrefixes()) {
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            if (prim) {
                deepest = prim;
                if (!prim.IsActive()) {
                    return fail(EffectInstance::tr("Nothing can be extracted to %1: %2 is inactive.").arg(toQString(parent), toQString(path)), errorMessage);
                }
                if (prim.IsInstance()) {
                    return fail(EffectInstance::tr("Nothing can be extracted to %1: nothing inside the instance %2 can be edited.")
                                    .arg(toQString(parent), toQString(path)),
                                errorMessage);
                }
                if (prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
                    return fail(EffectInstance::tr("Nothing can be extracted to %1: it is inside the point instancer %2, which draws nothing "
                                                   "but its instances. Choose another Primitive Path.")
                                    .arg(toQString(parent), toQString(path)),
                                errorMessage);
                }
            }
            if ((!prim || !prim.IsDefined()) && defined->insert(path).second) {
                xforms->push_back(path);
            }
        }
        destination->parentExists = deepest && (deepest.GetPath() == parent);
        destination->parentToWorld = deepest ? xformCache->GetLocalToWorldTransform(deepest) : PXR_NS::GfMatrix4d(1.);
        destination->singular = isSingular(destination->parentToWorld);
        destination->worldToParent = destination->singular ? PXR_NS::GfMatrix4d(1.) : destination->parentToWorld.GetInverse();

        return true;
    }

    // Reads the prototypes of one instancer, each once.
    class PrototypeReader {
    public:
        enum StatusEnum {
            eStatusUnread = 0,
            eStatusFound,
            eStatusMissing,
            eStatusInactive
        };

        struct Entry {
            StatusEnum status = eStatusUnread;
            // In Extraction::prototypes.
            std::size_t index = 0;
            PXR_NS::GfMatrix4d transform = PXR_NS::GfMatrix4d(1.);
        };

        PrototypeReader(const PXR_NS::UsdStageRefPtr& stage,
                        const PXR_NS::UsdGeomPointInstancer& instancer,
                        PXR_NS::UsdTimeCode time,
                        Extraction* extraction)
            : _stage(stage)
            , _time(time)
            , _extraction(extraction)
        {
            instancer.GetPrototypesRel().GetForwardedTargets(&_targets);
            _entries.resize(_targets.size());
        }

        // Null when the instancer has no prototype of that number.
        const Entry* get(int number)
        {
            if ((number < 0) || ((std::size_t)number >= _targets.size())) {
                return nullptr;
            }
            Entry& entry = _entries[number];
            if (entry.status == eStatusUnread) {
                read(_targets[number], &entry);
            }

            return &entry;
        }

        const PXR_NS::SdfPath& getPath(int number) const
        {
            return _targets[number];
        }

    private:
        void read(const PXR_NS::SdfPath& path,
                  Entry* entry)
        {
            _extraction->readPaths.push_back(path.GetPrimPath().GetString());
            const PXR_NS::UsdPrim prim = path.IsPrimPath() ? _stage->GetPrimAtPath(path) : PXR_NS::UsdPrim();
            if (!prim) {
                entry->status = eStatusMissing;

                return;
            }
            if (!prim.IsActive()) {
                entry->status = eStatusInactive;

                return;
            }
            entry->status = eStatusFound;
            entry->index = _extraction->prototypes.size();
            const PXR_NS::UsdGeomXformable xformable(prim);
            if (xformable) {
                bool resetsXformStack = false;
                xformable.GetLocalTransformation(&entry->transform, &resetsXformStack, _time);
            }
            Prototype prototype;
            prototype.path = path;
            prototype.needsXformType = !xformable;
            prototype.instanceable = prim.IsInstanceable();
            _extraction->prototypes.push_back(prototype);
        }

        PXR_NS::UsdStageRefPtr _stage;
        PXR_NS::UsdTimeCode _time;
        Extraction* _extraction;
        PXR_NS::SdfPathVector _targets;
        std::vector<Entry> _entries;
    };

    std::vector<std::int64_t>
    readMaskedIds(const PXR_NS::UsdGeomPointInstancer& instancer,
                  PXR_NS::UsdTimeCode time)
    {
        PXR_NS::VtInt64Array hidden;
        instancer.GetInvisibleIdsAttr().Get(&hidden, time);
        std::vector<std::int64_t> masked(hidden.cbegin(), hidden.cend());
        PXR_NS::SdfInt64ListOp inactive;
        if (instancer.GetPrim().GetMetadata(PXR_NS::UsdGeomTokens->inactiveIds, &inactive)) {
            const std::vector<std::int64_t> ids = inactive.GetAppliedItems();
            masked.insert(masked.end(), ids.begin(), ids.end());
        }
        std::sort(masked.begin(), masked.end());

        return masked;
    }

    U64
    digestOf(const Extraction& extraction)
    {
        ContentHasher hasher;
        hasher.appendU64(extraction.xforms.size());
        for (const PXR_NS::SdfPath& path : extraction.xforms) {
            hasher.appendString(path.GetString());
        }
        hasher.appendU64(extraction.prototypes.size());
        for (const Prototype& prototype : extraction.prototypes) {
            hasher.appendString(prototype.path.GetString());
            hasher.appendBool(prototype.needsXformType);
            hasher.appendBool(prototype.instanceable);
        }
        hasher.appendU64(extraction.prims.size());
        for (const ExtractedPrim& prim : extraction.prims) {
            hasher.appendString(prim.path.GetString());
            hasher.appendU64(prim.prototype);
            hasher.appendBytes(prim.transform.data(), 16 * sizeof(double));
            hasher.appendBool(prim.resetsXformStack);
        }
        hasher.appendU64(extraction.removals.size());
        for (const InstanceAuthoring::Removal& removal : extraction.removals) {
            hasher.appendU64(removal.digest);
        }

        return hasher.finalize();
    }
} // anonymous namespace

bool
readPointInstances(const PXR_NS::UsdStageRefPtr& stage,
                   const std::vector<InstanceSelector::Entry>& entries,
                   const Settings& settings,
                   double frame,
                   const std::function<double(double)>& frameToTime,
                   const std::function<bool()>& aborted,
                   Extraction* extraction,
                   std::string* errorMessage)
{
    *extraction = Extraction();
    errorMessage->clear();
    const std::string prefix = (settings.primName.empty() ? std::string("instance") : settings.primName) + "_";
    if (!PXR_NS::SdfPath::IsValidIdentifier(prefix)) {
        return fail(EffectInstance::tr("\"%1\" cannot start a prim name: use letters, digits and underscores, and no digit first.")
                        .arg(QString::fromStdString(settings.primName)),
                    errorMessage);
    }

    const PXR_NS::UsdTimeCode time(frameToTime(frame));
    std::vector<InstanceSelector::Selection> selections;
    std::vector<PXR_NS::SdfPath> instancers;
    extraction->readPaths.push_back(settings.primPath.GetString());
    for (const InstanceSelector::Entry& entry : entries) {
        extraction->readPaths.push_back(entry.path);
        InstanceSelector::Selection selection;
        if (!InstanceSelector::resolve(stage, entry, time, &selection, errorMessage)) {
            return false;
        }
        extraction->warnings.insert(extraction->warnings.end(), selection.warnings.begin(), selection.warnings.end());
        if (selection.indices.empty()) {
            continue;
        }
        instancers.push_back(selection.path);
        selections.push_back(std::move(selection));
    }
    if (selections.empty()) {
        return true;
    }
    if (!checkNotPrototypes(stage, instancers, aborted, errorMessage)) {
        return false;
    }

    PXR_NS::UsdGeomXformCache xformCache(time);
    PathSet defined;
    // The instance each path was given to, when instancers can compete for one.
    std::unordered_map<PXR_NS::SdfPath, std::pair<std::size_t, std::int64_t>, PXR_NS::SdfPath::Hash> owners;
    for (std::size_t s = 0; s < selections.size(); ++s) {
        const InstanceSelector::Selection& selection = selections[s];
        const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(selection.path));
        if (instancer.ComputeVisibility(time) == PXR_NS::UsdGeomTokens->invisible) {
            extraction->warnings.push_back(EffectInstance::tr("%1 is hidden, so none of its instances is extracted.").arg(toQString(selection.path)).toStdString());
            continue;
        }

        PXR_NS::VtIntArray protoIndices;
        instancer.GetProtoIndicesAttr().Get(&protoIndices, time);
        // Without the prototypes' own transforms, since asking for them fails as a whole when a
        // single instance has a wrong prototype number.
        PXR_NS::VtArray<PXR_NS::GfMatrix4d> transforms;
        if (!instancer.ComputeInstanceTransformsAtTime(&transforms, time, time, PXR_NS::UsdGeomPointInstancer::ExcludeProtoXform, PXR_NS::UsdGeomPointInstancer::IgnoreMask)
            || ((std::int64_t)transforms.size() != selection.instanceCount) || (protoIndices.size() != transforms.size())) {
            return fail(EffectInstance::tr("The instances of %1 have no usable transforms. Give it one position per instance.").arg(toQString(selection.path)),
                        errorMessage);
        }
        const std::vector<std::int64_t> maskedIds = readMaskedIds(instancer, time);
        const PXR_NS::GfMatrix4d instancerToWorld = xformCache.GetLocalToWorldTransform(instancer.GetPrim());
        PrototypeReader prototypes(stage, instancer, time, extraction);

        Destination destination;
        std::size_t checkedPrototypes = extraction->prototypes.size();
        std::vector<std::int64_t> extractedIds;
        IndexList masked;
        IndexList unnumbered;
        IndexList missing;
        IndexList inactive;
        std::size_t count = 0;
        for (const InstanceSelector::IndexRange& range : selection.indices) {
            for (std::int64_t i = range.first; i <= range.last; ++i) {
                if ((++count % kPollInterval == 0) && aborted && aborted()) {
                    return false;
                }
                const std::int64_t id = selection.getId(i);
                if (std::binary_search(maskedIds.begin(), maskedIds.end(), id)) {
                    masked.add(i);
                    continue;
                }
                const int number = protoIndices.cdata()[i];
                const PrototypeReader::Entry* prototype = prototypes.get(number);
                if (!prototype) {
                    unnumbered.add(i);
                    continue;
                }
                if (prototype->status != PrototypeReader::eStatusFound) {
                    ((prototype->status == PrototypeReader::eStatusInactive) ? inactive : missing).add(i);
                    continue;
                }
                if (destination.parent.IsEmpty()) {
                    const PXR_NS::SdfPath parent = settings.flatten ? settings.primPath : settings.primPath.AppendChild(selection.path.GetNameToken());
                    if (!readDestination(stage, parent, &xformCache, &defined, &extraction->xforms, &destination, errorMessage)) {
                        return false;
                    }
                }
                for (; checkedPrototypes < extraction->prototypes.size(); ++checkedPrototypes) {
                    const PXR_NS::SdfPath& path = extraction->prototypes[checkedPrototypes].path;
                    if (destination.parent.HasPrefix(path)) {
                        return fail(EffectInstance::tr("Nothing can be extracted to %1: it is inside the prototype %2, which would then hold "
                                                       "itself. Choose another Primitive Path.")
                                        .arg(toQString(destination.parent), toQString(path)),
                                    errorMessage);
                    }
                }

                ExtractedPrim prim;
                prim.path = destination.parent.AppendChild(PXR_NS::TfToken(prefix + std::to_string(i)));
                prim.prototype = prototype->index;
                prim.resetsXformStack = destination.singular;
                prim.transform = prototype->transform * transforms.cdata()[i] * instancerToWorld;
                if (!destination.singular) {
                    prim.transform *= destination.worldToParent;
                }
                if (destination.parentExists && stage->GetPrimAtPath(prim.path)) {
                    return fail(EffectInstance::tr("The input already has a prim at %1, where %2[%3] would be extracted. Change Primitive Path or "
                                                   "Primitive Name.")
                                    .arg(toQString(prim.path), toQString(selection.path), QString::number(i)),
                                errorMessage);
                }
                if (selections.size() > 1) {
                    const auto owner = owners.emplace(prim.path, std::make_pair(s, i));
                    if (!owner.second) {
                        return fail(EffectInstance::tr("%1[%2] and %3[%4] would both be extracted to %5. Extract them with separate nodes that "
                                                       "differ in Primitive Path or Primitive Name%6.")
                                        .arg(toQString(selections[owner.first->second.first].path), QString::number(owner.first->second.second),
                                             toQString(selection.path), QString::number(i), toQString(prim.path),
                                             settings.flatten ? EffectInstance::tr(", or turn Flatten Hierarchy off") : QString()),
                                    errorMessage);
                    }
                }
                extraction->prims.push_back(prim);
                extractedIds.push_back(id);
            }
        }

        const std::pair<const IndexList*, QString> skipped[] = {
            { &masked, EffectInstance::tr("Already hidden or inactive, so not extracted: %1.") },
            { &unnumbered, EffectInstance::tr("Not extracted, their prototype number being out of range: %1.") },
            { &missing, EffectInstance::tr("Not extracted, no loaded prim being at their prototype's path: %1.") },
            { &inactive, EffectInstance::tr("Not extracted, their prototype being inactive: %1.") },
        };
        for (const std::pair<const IndexList*, QString>& reason : skipped) {
            if (!reason.first->ranges.empty()) {
                extraction->warnings.push_back(reason.second.arg(reason.first->describe(selection.path)).toStdString());
            }
        }
        if (!extractedIds.empty()) {
            InstanceAuthoring::Removal removal;
            if (!InstanceAuthoring::readRemoval(stage, selection.path, settings.removal, extractedIds, std::vector<double>(1, frame), frameToTime, aborted, &removal, errorMessage)) {
                return false;
            }
            extraction->removals.push_back(removal);
        }
    }
    extraction->digest = digestOf(*extraction);

    return true;
} // readPointInstances

bool
authorExtraction(const SceneLayerEdit& edit,
                 const Extraction& extraction,
                 const std::function<bool()>& aborted,
                 std::string* errorMessage)
{
    errorMessage->clear();
    if (!edit.layer) {
        return fail(EffectInstance::tr("No layer to author."), errorMessage);
    }
    const PXR_NS::TfToken xformType("Xform");
    const PXR_NS::TfToken opName("xformOp:transform");
    const PXR_NS::VtValue order(PXR_NS::VtTokenArray { opName });
    const PXR_NS::VtValue resettingOrder(PXR_NS::VtTokenArray { PXR_NS::UsdGeomXformOpTypes->resetXformStack, opName });
    std::vector<PXR_NS::VtValue> references;
    references.reserve(extraction.prototypes.size());
    for (const Prototype& prototype : extraction.prototypes) {
        PXR_NS::SdfReferenceListOp reference;
        reference.SetPrependedItems({ PXR_NS::SdfReference(std::string(), prototype.path) });
        references.push_back(PXR_NS::VtValue(reference));
    }

    PXR_NS::SdfChangeBlock block;
    PXR_NS::TfErrorMark mark;
    const auto failAt = [&mark, errorMessage](const PXR_NS::SdfPath& path) {
        mark.Clear();

        return fail(EffectInstance::tr("USD could not author %1.").arg(toQString(path)), errorMessage);
    };
    for (const PXR_NS::SdfPath& path : extraction.xforms) {
        const PXR_NS::SdfPrimSpecHandle prim = PXR_NS::SdfCreatePrimInLayer(edit.layer, path);
        if (!prim) {
            return failAt(path);
        }
        prim->SetSpecifier(PXR_NS::SdfSpecifierDef);
        prim->SetTypeName(xformType);
    }
    PXR_NS::SdfPath parentPath;
    PXR_NS::SdfPrimSpecHandle parent;
    std::size_t count = 0;
    for (const ExtractedPrim& extracted : extraction.prims) {
        if ((++count % kPollInterval == 0) && aborted && aborted()) {
            mark.Clear();

            return false;
        }
        if (extracted.path.GetParentPath() != parentPath) {
            parentPath = extracted.path.GetParentPath();
            parent = PXR_NS::SdfCreatePrimInLayer(edit.layer, parentPath);
            if (!parent) {
                return failAt(parentPath);
            }
        }
        const Prototype& prototype = extraction.prototypes[extracted.prototype];
        const PXR_NS::SdfPrimSpecHandle prim = PXR_NS::SdfPrimSpec::New(parent, extracted.path.GetName(), PXR_NS::SdfSpecifierDef,
                                                                        prototype.needsXformType ? xformType.GetString() : std::string());
        const PXR_NS::SdfAttributeSpecHandle transform = prim ? PXR_NS::SdfAttributeSpec::New(prim, opName.GetString(), PXR_NS::SdfValueTypeNames->Matrix4d)
                                                              : PXR_NS::SdfAttributeSpecHandle();
        const PXR_NS::SdfAttributeSpecHandle opOrder = transform ? PXR_NS::SdfAttributeSpec::New(prim, PXR_NS::UsdGeomTokens->xformOpOrder.GetString(), PXR_NS::SdfValueTypeNames->TokenArray, PXR_NS::SdfVariabilityUniform)
                                                                 : PXR_NS::SdfAttributeSpecHandle();
        if (!opOrder || !transform->SetDefaultValue(PXR_NS::VtValue(extracted.transform)) || !opOrder->SetDefaultValue(extracted.resetsXformStack ? resettingOrder : order)) {
            return failAt(extracted.path);
        }
        prim->SetInfo(PXR_NS::SdfFieldKeys->References, references[extracted.prototype]);
        if (prototype.instanceable) {
            prim->SetInstanceable(false);
        }
    }
    if (!mark.IsClean()) {
        return failAt(extraction.prims.empty() ? edit.layer->GetPseudoRoot()->GetPath() : extraction.prims.front().path);
    }

    return InstanceAuthoring::authorRemovals(edit, extraction.removals, errorMessage);
} // authorExtraction
} // namespace InstanceExtraction

NATRON_NAMESPACE_EXIT
