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

#include "InstanceAuthoring.h"

#include <algorithm>
#include <iterator>

#include <QString>

#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"

#include <pxr/usd/usd/attributeQuery.h>

NATRON_NAMESPACE_ENTER

namespace InstanceAuthoring {
namespace {
    void
    sortUnique(std::vector<std::int64_t>* ids)
    {
        if (!std::is_sorted(ids->begin(), ids->end())) {
            std::sort(ids->begin(), ids->end());
        }
        ids->erase(std::unique(ids->begin(), ids->end()), ids->end());
    }

    // hidden and the sorted ids from begin to end together, sorted, each id once.
    PXR_NS::VtInt64Array
    uniteIds(const PXR_NS::VtInt64Array& hidden,
             const std::int64_t* begin,
             const std::int64_t* end)
    {
        std::vector<std::int64_t> sortedHidden(hidden.cbegin(), hidden.cend());
        sortUnique(&sortedHidden);
        std::vector<std::int64_t> united;
        united.reserve(sortedHidden.size() + (std::size_t)(end - begin));
        std::set_union(sortedHidden.begin(), sortedHidden.end(), begin, end, std::back_inserter(united));

        return PXR_NS::VtInt64Array(united.begin(), united.end());
    }

    U64
    digestOf(const Removal& removal)
    {
        ContentHasher hasher;
        hasher.appendString(removal.instancer.GetString());
        hasher.appendU64((U64)removal.mode);
        hasher.appendBytes(removal.ids.data(), removal.ids.size() * sizeof(std::int64_t));
        hasher.appendU64(removal.frames.size());
        for (double frame : removal.frames) {
            hasher.appendDouble(frame);
        }
        hasher.appendU64(removal.invisibleIds.size());
        for (std::size_t i = 0; i < removal.invisibleIds.size(); ++i) {
            // readRemoval() shares the storage of equal neighbours, so this follows from the values.
            const bool repeated = (i > 0) && removal.invisibleIds[i].IsIdentical(removal.invisibleIds[i - 1]);
            hasher.appendBool(repeated);
            if (!repeated) {
                hasher.appendBytes(removal.invisibleIds[i].cdata(), removal.invisibleIds[i].size() * sizeof(std::int64_t));
            }
        }

        return hasher.finalize();
    }

    bool
    authorRemoval(const SceneLayerEdit& edit,
                  const Removal& removal)
    {
        const PXR_NS::SdfPrimSpecHandle prim = PXR_NS::SdfCreatePrimInLayer(edit.layer, removal.instancer);
        if (!prim) {
            return false;
        }
        if (removal.mode == eRemovalDeactivate) {
            // UsdGeomPointInstancer::DeactivateIds() would author an explicit list, which drops the
            // ids the input deactivates.
            PXR_NS::SdfInt64ListOp inactiveIds;
            inactiveIds.SetAppendedItems(removal.ids);
            prim->SetInfo(PXR_NS::UsdGeomTokens->inactiveIds, PXR_NS::VtValue(inactiveIds));

            return true;
        }

        const PXR_NS::SdfPath path = removal.instancer.AppendProperty(PXR_NS::UsdGeomTokens->invisibleIds);
        PXR_NS::SdfAttributeSpecHandle attribute = edit.layer->GetAttributeAtPath(path);
        if (!attribute) {
            attribute = PXR_NS::SdfAttributeSpec::New(prim, PXR_NS::UsdGeomTokens->invisibleIds.GetString(), PXR_NS::SdfValueTypeNames->Int64Array);
        }
        if (!attribute) {
            return false;
        }
        if (removal.frames.empty()) {
            return attribute->SetDefaultValue(PXR_NS::VtValue(removal.invisibleIds.front()));
        }
        for (std::size_t i = 0; i < removal.frames.size(); ++i) {
            edit.layer->SetTimeSample(path, SceneNodeAuthoring::frameToTimeCode(edit, removal.frames[i]).GetValue(), removal.invisibleIds[i]);
        }

        return true;
    }
} // anonymous namespace

bool
readRemoval(const PXR_NS::UsdStageRefPtr& stage,
            const PXR_NS::SdfPath& path,
            RemovalModeEnum mode,
            const std::vector<std::int64_t>& ids,
            const std::vector<double>& frames,
            const std::function<double(double)>& frameToTime,
            const std::function<bool()>& aborted,
            Removal* removal,
            std::string* errorMessage)
{
    InstanceSelector::TimedIds sorted;
    sorted.all = ids;
    sortUnique(&sorted.all);

    return readRemovalOverTime(stage, path, mode, sorted, frames, frameToTime, aborted, removal, errorMessage);
}

bool
readRemovalOverTime(const PXR_NS::UsdStageRefPtr& stage,
                    const PXR_NS::SdfPath& path,
                    RemovalModeEnum mode,
                    const InstanceSelector::TimedIds& ids,
                    const std::vector<double>& frames,
                    const std::function<double(double)>& frameToTime,
                    const std::function<bool()>& aborted,
                    Removal* removal,
                    std::string* errorMessage)
{
    *removal = Removal();
    errorMessage->clear();
    const PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(path) : PXR_NS::UsdPrim();
    if (!prim || !prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
        *errorMessage = EffectInstance::tr("%1 is not a point instancer.").arg(QString::fromStdString(path.GetString())).toStdString();

        return false;
    }
    if (frames.empty()) {
        *errorMessage = EffectInstance::tr("There is no frame to read %1 at.").arg(QString::fromStdString(path.GetString())).toStdString();

        return false;
    }
    if ((mode == eRemovalHide) && !ids.perTime.empty() && (ids.perTime.size() != frames.size())) {
        *errorMessage = EffectInstance::tr("The instances of %1 were not read at the frames to author.").arg(QString::fromStdString(path.GetString())).toStdString();

        return false;
    }
    removal->instancer = path;
    removal->mode = mode;
    removal->ids = ids.all;
    if ((mode == eRemovalDeactivate) || removal->ids.empty()) {
        removal->digest = digestOf(*removal);

        return true;
    }

    const PXR_NS::UsdGeomPointInstancer instancer(prim);
    const PXR_NS::UsdAttributeQuery invisibleIds(instancer.GetInvisibleIdsAttr());
    // Hydra looks at the mask again over time only when invisibleIds itself has several samples.
    // The mask has one element per instance, so varying ids and a varying number of instances need
    // them even though every sample is the same.
    const bool varying = !ids.perTime.empty() || invisibleIds.ValueMightBeTimeVarying() || instancer.GetIdsAttr().ValueMightBeTimeVarying()
        || instancer.GetProtoIndicesAttr().ValueMightBeTimeVarying();
    std::vector<double> readFrames(1, frames.front());
    if (varying && (frames.size() > 1)) {
        readFrames = frames;
        removal->frames = frames;
    }
    removal->invisibleIds.reserve(readFrames.size());
    PXR_NS::VtInt64Array previous;
    for (std::size_t i = 0; i < readFrames.size(); ++i) {
        if (aborted && aborted()) {
            return false;
        }
        PXR_NS::VtInt64Array hidden;
        invisibleIds.Get(&hidden, PXR_NS::UsdTimeCode(frameToTime(readFrames[i])));
        const bool sameIds = (i > 0) && (ids.perTime.empty() || ids.perTime[i].IsIdentical(ids.perTime[i - 1]));
        if (sameIds && (hidden == previous)) {
            removal->invisibleIds.push_back(removal->invisibleIds.back());
            continue;
        }
        const std::int64_t* begin = ids.perTime.empty() ? removal->ids.data() : ids.perTime[i].cdata();
        const std::size_t count = ids.perTime.empty() ? removal->ids.size() : ids.perTime[i].size();
        PXR_NS::VtInt64Array united = (hidden.empty() && !ids.perTime.empty()) ? ids.perTime[i] : uniteIds(hidden, begin, begin + count);
        previous = hidden;
        if (!removal->invisibleIds.empty() && (united == removal->invisibleIds.back())) {
            united = removal->invisibleIds.back();
        }
        removal->invisibleIds.push_back(united);
    }
    removal->digest = digestOf(*removal);

    return true;
} // readRemovalOverTime

bool
authorRemovals(const SceneLayerEdit& edit,
               const std::vector<Removal>& removals,
               std::string* errorMessage)
{
    if (!edit.layer) {
        *errorMessage = EffectInstance::tr("No layer to author.").toStdString();

        return false;
    }
    PXR_NS::SdfChangeBlock block;
    for (const Removal& removal : removals) {
        if (removal.ids.empty()) {
            continue;
        }
        PXR_NS::TfErrorMark mark;
        const bool authored = authorRemoval(edit, removal) && mark.IsClean();
        mark.Clear();
        if (!authored) {
            *errorMessage = EffectInstance::tr("USD could not remove instances of %1.").arg(QString::fromStdString(removal.instancer.GetString())).toStdString();

            return false;
        }
    }

    return true;
}
} // namespace InstanceAuthoring

NATRON_NAMESPACE_EXIT
