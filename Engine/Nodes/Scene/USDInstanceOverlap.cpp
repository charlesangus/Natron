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

#include "USDInstanceOverlap.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/Geo/InstanceOverlap.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/InstanceAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneRayCaster.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"

#include <pxr/base/vt/typeHeaders.h>
#include <pxr/base/vt/visitValue.h>

NATRON_NAMESPACE_ENTER

namespace {
typedef InstanceOverlap::Vec3 Vec3;

// Everything the solve reads of the knobs.
struct OverlapSettings {
    InstanceOverlap::Shape shape = InstanceOverlap::Shape::OrientedBox;
    double padding = 0.;
    InstanceOverlap::UpAxis upAxis = InstanceOverlap::UpAxis::Y;
    InstanceOverlap::Mode mode = InstanceOverlap::Mode::Remove;
    InstanceOverlap::Priority priority = InstanceOverlap::Priority::Random;
    std::string priorityAttribute;
    int seed = 0;
    int iterations = 10;
    InstanceOverlap::LeftoverAction leftoverAction = InstanceOverlap::LeftoverAction::Remove;
    bool hideInstead = false;
    std::string outputGroup;
    USDInstanceOverlap::CollisionPurposeEnum purpose = USDInstanceOverlap::eCollisionPurposeDefault;
};

// One attribute to author on the node's layer: a default value, time samples, or both.
struct AuthoredAttribute {
    PXR_NS::SdfPath prim;
    PXR_NS::TfToken name;
    PXR_NS::SdfValueTypeName typeName;
    PXR_NS::SdfVariability variability = PXR_NS::SdfVariabilityVarying;
    // Set for a primvar the node creates, which needs its interpolation authored.
    PXR_NS::TfToken interpolation;
    bool hasDefault = false;
    PXR_NS::VtValue defaultValue;
    // In time codes of the input stage, which the node's layer shares.
    std::vector<std::pair<double, PXR_NS::VtValue>> samples;
};

// What the solve of every selected instancer authors. It holds nothing of the stage it was read from.
struct Solve {
    std::vector<AuthoredAttribute> attributes;
    std::vector<InstanceAuthoring::Removal> removals;
    std::vector<std::string> warnings;
    // What SceneEvaluationContext::reach takes.
    std::vector<std::string> loadReach;
    U64 digest = 0;

    bool authorsNothing() const
    {
        return attributes.empty() && removals.empty();
    }
};

typedef std::shared_ptr<const Solve> SolvePtr;

std::string
pathText(const PXR_NS::SdfPath& path)
{
    return path.GetString();
}

// Keeps the elements whose keep entry is true, stride values per element. Empty for an array of
// another length or a type it does not know.
struct ArrayFilter {
    const std::vector<bool>* keep;
    std::size_t stride;

    template <typename T>
    PXR_NS::VtValue operator()(const PXR_NS::VtArray<T>& values) const
    {
        if (values.size() != keep->size() * stride) {
            return PXR_NS::VtValue();
        }
        PXR_NS::VtArray<T> kept;
        kept.reserve(values.size());
        const T* data = values.cdata();
        for (std::size_t i = 0; i < keep->size(); ++i) {
            if ((*keep)[i]) {
                for (std::size_t k = 0; k < stride; ++k) {
                    kept.push_back(data[i * stride + k]);
                }
            }
        }

        return PXR_NS::VtValue(kept);
    }

    PXR_NS::VtValue operator()(const PXR_NS::VtValue& value) const
    {
        if (value.IsHolding<PXR_NS::VtArray<PXR_NS::SdfAssetPath>>()) {
            return (*this)(value.UncheckedGet<PXR_NS::VtArray<PXR_NS::SdfAssetPath>>());
        }
        if (value.IsHolding<PXR_NS::VtArray<PXR_NS::SdfTimeCode>>()) {
            return (*this)(value.UncheckedGet<PXR_NS::VtArray<PXR_NS::SdfTimeCode>>());
        }

        return PXR_NS::VtValue();
    }
};

template <typename T>
bool
appendScalars(const PXR_NS::VtValue& value,
              std::vector<double>* out)
{
    if (!value.IsHolding<PXR_NS::VtArray<T>>()) {
        return false;
    }
    const PXR_NS::VtArray<T>& values = value.UncheckedGet<PXR_NS::VtArray<T>>();
    out->reserve(values.size());
    for (const T& v : values) {
        out->push_back((double)v);
    }

    return true;
}

template <typename T>
bool
appendLengths(const PXR_NS::VtValue& value,
              std::vector<double>* out)
{
    if (!value.IsHolding<PXR_NS::VtArray<T>>()) {
        return false;
    }
    const PXR_NS::VtArray<T>& values = value.UncheckedGet<PXR_NS::VtArray<T>>();
    out->reserve(values.size());
    for (const T& v : values) {
        out->push_back((double)v.GetLength());
    }

    return true;
}

// One number per element of a numeric array: the value, or a vector's length.
bool
readNumbers(const PXR_NS::VtValue& value,
            std::vector<double>* out)
{
    return appendScalars<float>(value, out) || appendScalars<double>(value, out) || appendScalars<int>(value, out)
        || appendScalars<std::int64_t>(value, out) || appendScalars<unsigned int>(value, out) || appendScalars<PXR_NS::GfHalf>(value, out)
        || appendLengths<PXR_NS::GfVec3f>(value, out) || appendLengths<PXR_NS::GfVec3d>(value, out) || appendLengths<PXR_NS::GfVec3h>(value, out)
        || appendLengths<PXR_NS::GfVec2f>(value, out) || appendLengths<PXR_NS::GfVec2d>(value, out);
}

PXR_NS::TfTokenVector
purposesOf(USDInstanceOverlap::CollisionPurposeEnum purpose,
           bool fallback)
{
    // Default, then the render or proxy stand-in when a prototype has nothing at the first.
    const PXR_NS::TfToken& preferred = (purpose == USDInstanceOverlap::eCollisionPurposeProxy) ? PXR_NS::UsdGeomTokens->proxy : PXR_NS::UsdGeomTokens->render;
    const PXR_NS::TfToken& other = (purpose == USDInstanceOverlap::eCollisionPurposeProxy) ? PXR_NS::UsdGeomTokens->render : PXR_NS::UsdGeomTokens->proxy;

    return fallback ? PXR_NS::TfTokenVector { PXR_NS::UsdGeomTokens->default_, other } : PXR_NS::TfTokenVector { PXR_NS::UsdGeomTokens->default_, preferred };
}

SceneCollisionPurposeEnum
casterPurposeOf(USDInstanceOverlap::CollisionPurposeEnum purpose)
{
    switch (purpose) {
    case USDInstanceOverlap::eCollisionPurposeRender:
        return eSceneCollisionPurposeRender;
    case USDInstanceOverlap::eCollisionPurposeProxy:
        return eSceneCollisionPurposeProxy;
    case USDInstanceOverlap::eCollisionPurposeDefault:
        break;
    }

    return eSceneCollisionPurposeDefault;
}

InstanceOverlap::Prototype
prototypeOf(const PXR_NS::UsdPrim& prim,
            PXR_NS::UsdGeomBBoxCache& preferred,
            PXR_NS::UsdGeomBBoxCache& fallback)
{
    InstanceOverlap::Prototype prototype;
    if (!prim) {
        return prototype;
    }
    PXR_NS::GfRange3d range = preferred.ComputeUntransformedBound(prim).ComputeAlignedRange();
    if (range.IsEmpty()) {
        range = fallback.ComputeUntransformedBound(prim).ComputeAlignedRange();
    }
    if (range.IsEmpty()) {
        return prototype;
    }
    for (int a = 0; a < 3; ++a) {
        prototype.boundsMin[a] = range.GetMin()[a];
        prototype.boundsMax[a] = range.GetMax()[a];
    }

    return prototype;
}

// What one instancer's solve needs besides its stage.
struct SolveContext {
    const OverlapSettings* settings = nullptr;
    PXR_NS::UsdTimeCode time;
    std::vector<double> frames;
    std::function<double(double)> frameToTime;
    std::function<bool()> aborted;
    PXR_NS::UsdGeomBBoxCache* preferredBounds = nullptr;
    PXR_NS::UsdGeomBBoxCache* fallbackBounds = nullptr;
    // Null when Push does not re-project.
    std::shared_ptr<const SceneRayCaster> caster;
    SceneRayCaster::Filter casterFilter;
};

// How one instancer's per-instance arrays change: which instances go and how far each moves.
struct InstanceEdit {
    std::size_t count = 0;
    bool hasIds = false;
    std::vector<bool> keep;
    std::unordered_set<std::int64_t> removedIds;
    // In the instancer's space, by instance number at the solve time and by id.
    std::vector<PXR_NS::GfVec3f> offsets;
    std::unordered_map<std::int64_t, PXR_NS::GfVec3f> offsetsById;
    bool removes = false;
    bool moves = false;
};

// The keep mask and offsets of the elements of an array read at time. A default value is one the
// instancer has at the solve time, so it goes by the ids then.
bool
elementsAt(const PXR_NS::UsdGeomPointInstancer& instancer,
           const InstanceEdit& edit,
           PXR_NS::UsdTimeCode time,
           std::vector<bool>* keep,
           std::vector<PXR_NS::GfVec3f>* offsets)
{
    if (!edit.hasIds || time.IsDefault()) {
        *keep = edit.keep;
        *offsets = edit.offsets;

        return true;
    }
    PXR_NS::VtInt64Array ids;
    if (!instancer.GetIdsAttr().Get(&ids, time)) {
        return false;
    }
    keep->assign(ids.size(), true);
    offsets->assign(ids.size(), PXR_NS::GfVec3f(0.f));
    for (std::size_t i = 0; i < ids.size(); ++i) {
        (*keep)[i] = edit.removedIds.find(ids[i]) == edit.removedIds.end();
        const std::unordered_map<std::int64_t, PXR_NS::GfVec3f>::const_iterator offset = edit.offsetsById.find(ids[i]);
        if (offset != edit.offsetsById.end()) {
            (*offsets)[i] = offset->second;
        }
    }

    return true;
}

// The times an attribute's values are read and authored at: its time samples, or its default when
// it has none.
std::vector<PXR_NS::UsdTimeCode>
readTimesOf(const PXR_NS::UsdAttribute& attribute)
{
    std::vector<double> times;
    attribute.GetTimeSamples(&times);
    std::vector<PXR_NS::UsdTimeCode> reads;
    if (times.empty()) {
        reads.push_back(PXR_NS::UsdTimeCode::Default());
    }
    for (double time : times) {
        reads.push_back(PXR_NS::UsdTimeCode(time));
    }

    return reads;
}

/**
 * Whether an array attribute that no schema names holds one value per instance: at some read its
 * length is the instance count then. Lookup tables and other arrays never that long are left as
 * they are.
 **/
bool
holdsOnePerInstance(const PXR_NS::UsdGeomPointInstancer& instancer,
                    const PXR_NS::UsdAttribute& attribute,
                    const InstanceEdit& edit)
{
    for (const PXR_NS::UsdTimeCode& time : readTimesOf(attribute)) {
        PXR_NS::VtValue value;
        if (!attribute.Get(&value, time) || !value.IsArrayValued()) {
            continue;
        }
        std::vector<bool> keep;
        std::vector<PXR_NS::GfVec3f> offsets;
        if (elementsAt(instancer, edit, time, &keep, &offsets) && (value.GetArraySize() == keep.size())) {
            return true;
        }
    }

    return false;
}

/**
 * Reads attribute at each of its time samples, or its default when it has none, keeping only the
 * kept elements when remove is set and offsetting each element when positions is set. False with
 * *errorMessage set when an array does not hold stride values per instance, and with it empty
 * when aborted.
 **/
bool
editAttribute(const PXR_NS::UsdGeomPointInstancer& instancer,
              const PXR_NS::UsdAttribute& attribute,
              const InstanceEdit& edit,
              std::size_t stride,
              bool remove,
              bool positions,
              const std::function<bool()>& aborted,
              AuthoredAttribute* out,
              std::string* errorMessage)
{
    out->prim = instancer.GetPath();
    out->name = attribute.GetName();
    out->typeName = attribute.GetTypeName();
    out->variability = attribute.GetVariability();
    for (const PXR_NS::UsdTimeCode& time : readTimesOf(attribute)) {
        if (aborted && aborted()) {
            errorMessage->clear();

            return false;
        }
        PXR_NS::VtValue value;
        if (!attribute.Get(&value, time)) {
            continue;
        }
        std::vector<bool> keep;
        std::vector<PXR_NS::GfVec3f> offsets;
        if (!elementsAt(instancer, edit, time, &keep, &offsets)) {
            *errorMessage = EffectInstance::tr("USD could not read the ids of %1.").arg(QString::fromStdString(pathText(instancer.GetPath()))).toStdString();

            return false;
        }
        if (positions && value.IsHolding<PXR_NS::VtVec3fArray>()) {
            PXR_NS::VtVec3fArray moved = value.UncheckedGet<PXR_NS::VtVec3fArray>();
            if (moved.size() == offsets.size()) {
                for (std::size_t i = 0; i < moved.size(); ++i) {
                    moved[i] += offsets[i];
                }
                value = PXR_NS::VtValue(moved);
            }
        }
        if (remove) {
            const ArrayFilter filter = { &keep, stride };
            PXR_NS::VtValue kept = PXR_NS::VtVisitValue(value, filter);
            if (kept.IsEmpty()) {
                *errorMessage = EffectInstance::tr("%1 does not hold %2 value(s) for each of the %3 instances of %4, so overlapping "
                                                   "instances cannot be taken out of it. Turn Hide Instead on to hide them.")
                                    .arg(QString::fromStdString(attribute.GetName().GetString()))
                                    .arg((qulonglong)stride)
                                    .arg((qulonglong)keep.size())
                                    .arg(QString::fromStdString(pathText(instancer.GetPath())))
                                    .toStdString();

                return false;
            }
            value = kept;
        }
        if (time.IsDefault()) {
            out->hasDefault = true;
            out->defaultValue = value;
        } else {
            out->samples.emplace_back(time.GetValue(), value);
        }
    }

    return true;
} // editAttribute

/**
 * Solves the instancer at path and adds what it authors to *solve. False with *errorMessage set
 * when it cannot be read, and with it empty when aborted.
 **/
bool
solveInstancer(const PXR_NS::UsdStageRefPtr& stage,
               const PXR_NS::SdfPath& path,
               const SolveContext& context,
               Solve* solve,
               std::vector<std::string>* readPaths,
               std::string* errorMessage)
{
    const OverlapSettings& settings = *context.settings;
    const QString name = QString::fromStdString(pathText(path));
    const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(path));
    if (!instancer) {
        *errorMessage = EffectInstance::tr("%1 is not a point instancer.").arg(name).toStdString();

        return false;
    }
    PXR_NS::VtMatrix4dArray placements;
    PXR_NS::VtMatrix4dArray pivots;
    if (!instancer.ComputeInstanceTransformsAtTime(&placements, context.time, context.time, PXR_NS::UsdGeomPointInstancer::IncludeProtoXform, PXR_NS::UsdGeomPointInstancer::IgnoreMask)
        || !instancer.ComputeInstanceTransformsAtTime(&pivots, context.time, context.time, PXR_NS::UsdGeomPointInstancer::ExcludeProtoXform, PXR_NS::UsdGeomPointInstancer::IgnoreMask)
        || (pivots.size() != placements.size())) {
        *errorMessage = EffectInstance::tr("USD could not place the instances of %1.").arg(name).toStdString();

        return false;
    }
    const std::size_t count = placements.size();
    if (count == 0) {
        return true;
    }
    PXR_NS::VtIntArray protoIndices;
    instancer.GetProtoIndicesAttr().Get(&protoIndices, context.time);
    PXR_NS::SdfPathVector targets;
    instancer.GetPrototypesRel().GetForwardedTargets(&targets);
    std::vector<InstanceOverlap::Prototype> prototypes;
    prototypes.reserve(targets.size());
    for (const PXR_NS::SdfPath& target : targets) {
        prototypes.push_back(prototypeOf(stage->GetPrimAtPath(target), *context.preferredBounds, *context.fallbackBounds));
        readPaths->push_back(pathText(target));
    }

    InstanceEdit edit;
    edit.count = count;
    PXR_NS::VtInt64Array ids;
    edit.hasIds = instancer.GetIdsAttr().HasAuthoredValue();
    if (edit.hasIds && (!instancer.GetIdsAttr().Get(&ids, context.time) || (ids.size() != count))) {
        *errorMessage = EffectInstance::tr("The ids of %1 do not hold one id for each of its %2 instances.").arg(name).arg((qulonglong)count).toStdString();

        return false;
    }
    const std::vector<bool> visible = instancer.ComputeMaskAtTime(context.time, edit.hasIds ? &ids : nullptr);

    const PXR_NS::GfMatrix4d world = instancer.ComputeLocalToWorldTransform(context.time);
    const PXR_NS::GfMatrix4d toInstancer = world.GetInverse();
    std::vector<InstanceOverlap::Instance> instances(count);
    std::vector<PXR_NS::GfVec3d> pivotOffsets(count);
    for (std::size_t i = 0; i < count; ++i) {
        const PXR_NS::GfMatrix4d placement = placements[i] * world;
        InstanceOverlap::Instance& instance = instances[i];
        const PXR_NS::GfVec3d translation = placement.ExtractTranslation();
        for (int r = 0; r < 3; ++r) {
            instance.position[r] = translation[r];
            // USD matrices transform row vectors; the helper's linear part takes column vectors.
            for (int c = 0; c < 3; ++c) {
                instance.linear[r * 3 + c] = placement[c][r];
            }
        }
        const bool hasPrototype = (i < protoIndices.size()) && (protoIndices[i] >= 0) && ((std::size_t)protoIndices[i] < prototypes.size());
        const bool collides = hasPrototype && ((i >= visible.size()) || visible[i]);
        instance.prototype = collides ? (std::uint32_t)protoIndices[i] : (std::uint32_t)prototypes.size();
        pivotOffsets[i] = translation - (pivots[i] * world).ExtractTranslation();
    }

    std::vector<double> priorityValues;
    if (settings.priority != InstanceOverlap::Priority::Random) {
        const PXR_NS::UsdPrim prim = instancer.GetPrim();
        PXR_NS::UsdAttribute attribute = prim.GetAttribute(PXR_NS::TfToken(settings.priorityAttribute));
        if (!attribute || !attribute.HasValue()) {
            attribute = prim.GetAttribute(PXR_NS::TfToken("primvars:" + settings.priorityAttribute));
        }
        PXR_NS::VtValue value;
        if (!attribute || !attribute.Get(&value, context.time) || !readNumbers(value, &priorityValues) || (priorityValues.size() != count)) {
            *errorMessage = EffectInstance::tr("%1 has no numeric attribute or primvar \"%2\" with one value per instance to use as Priority Attribute.")
                                .arg(name)
                                .arg(QString::fromStdString(settings.priorityAttribute))
                                .toStdString();

            return false;
        }
    }

    InstanceOverlap::Options options;
    options.padding = settings.padding;
    options.mode = settings.mode;
    options.priority = settings.priority;
    options.priorityValues = priorityValues;
    options.seed = (std::uint32_t)settings.seed;
    options.iterations = settings.iterations;
    options.leftoverAction = settings.leftoverAction;
    options.abortRequested = context.aborted;
    if ((settings.mode == InstanceOverlap::Mode::Push) && context.caster) {
        SceneRayCaster::Filter filter = context.casterFilter;
        filter.skipInstancesOf.push_back(path);
        const std::shared_ptr<const SceneRayCaster> caster = context.caster;
        // The instancer's position is the prototype's origin, which is what rests on the surface;
        // the placed translation is offset from it by the prototype's own transform.
        options.reproject = [caster, filter, &pivotOffsets](std::size_t i, const Vec3& position) {
            const PXR_NS::GfVec3d placed(position[0], position[1], position[2]);
            const SceneRayCaster::Hit hit = caster->closestPoint(placed - pivotOffsets[i], std::numeric_limits<double>::infinity(), filter);
            InstanceOverlap::SurfacePoint out;
            if (!hit.isHit()) {
                out.position = position;

                return out;
            }
            const PXR_NS::GfVec3d projected = hit.point + pivotOffsets[i];
            out.position = { projected[0], projected[1], projected[2] };
            out.normal = { hit.geometricNormal[0], hit.geometricNormal[1], hit.geometricNormal[2] };

            return out;
        };
    }

    InstanceOverlap::Result result;
    try {
        const InstanceOverlap overlap(prototypes, settings.shape, settings.upAxis);
        result = overlap.run(instances, options);
    } catch (const std::exception& e) {
        *errorMessage = EffectInstance::tr("%1: %2").arg(name).arg(QString::fromUtf8(e.what())).toStdString();

        return false;
    }
    if (result.aborted) {
        errorMessage->clear();

        return false;
    }

    edit.keep.assign(count, true);
    edit.offsets.assign(count, PXR_NS::GfVec3f(0.f));
    std::vector<std::int64_t> removedIds;
    std::size_t removedCount = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::int64_t id = edit.hasIds ? ids[i] : (std::int64_t)i;
        if (result.removed[i]) {
            edit.keep[i] = false;
            edit.removedIds.insert(id);
            removedIds.push_back(id);
            ++removedCount;
        }
        if (result.moved[i]) {
            const InstanceOverlap::Vec3& moved = result.positions[i];
            const InstanceOverlap::Vec3& placed = instances[i].position;
            const PXR_NS::GfVec3d offset = toInstancer.TransformDir(PXR_NS::GfVec3d(moved[0] - placed[0], moved[1] - placed[1], moved[2] - placed[2]));
            edit.offsets[i] = PXR_NS::GfVec3f(offset);
            edit.offsetsById[id] = edit.offsets[i];
            edit.moves = true;
        }
    }
    const bool flags = !settings.outputGroup.empty();
    edit.removes = (removedCount > 0) && !flags && !settings.hideInstead;

    if (flags && (removedCount > 0 || edit.moves)) {
        AuthoredAttribute group;
        group.prim = path;
        group.name = PXR_NS::TfToken("primvars:" + settings.outputGroup);
        group.typeName = PXR_NS::SdfValueTypeNames->IntArray;
        group.interpolation = PXR_NS::UsdGeomTokens->vertex;
        PXR_NS::VtIntArray members(count, 0);
        for (std::size_t i = 0; i < count; ++i) {
            members[i] = (result.removed[i] || result.moved[i]) ? 1 : 0;
        }
        group.hasDefault = true;
        group.defaultValue = PXR_NS::VtValue(members);
        solve->attributes.push_back(group);
    }
    if (!flags && settings.hideInstead && (removedCount > 0)) {
        InstanceAuthoring::Removal removal;
        if (!InstanceAuthoring::readRemoval(stage, path, InstanceAuthoring::eRemovalHide, removedIds, context.frames, context.frameToTime, context.aborted, &removal, errorMessage)) {
            return false;
        }
        solve->removals.push_back(removal);
    }
    if (!edit.removes && !edit.moves) {
        return true;
    }

    const PXR_NS::UsdAttribute positions = instancer.GetPositionsAttr();
    std::vector<std::pair<PXR_NS::UsdAttribute, std::size_t>> arrays;
    if (edit.removes) {
        const PXR_NS::UsdAttribute schemaArrays[] = {
            instancer.GetProtoIndicesAttr(),
            instancer.GetIdsAttr(),
            positions,
            instancer.GetOrientationsAttr(),
            instancer.GetOrientationsfAttr(),
            instancer.GetScalesAttr(),
            instancer.GetVelocitiesAttr(),
            instancer.GetAccelerationsAttr(),
            instancer.GetAngularVelocitiesAttr(),
        };
        for (const PXR_NS::UsdAttribute& attribute : schemaArrays) {
            if (attribute && attribute.HasAuthoredValue()) {
                arrays.emplace_back(attribute, 1);
            }
        }
        for (const PXR_NS::UsdGeomPrimvar& primvar : PXR_NS::UsdGeomPrimvarsAPI(instancer).GetAuthoredPrimvars()) {
            const PXR_NS::TfToken interpolation = primvar.GetInterpolation();
            if ((interpolation == PXR_NS::UsdGeomTokens->constant) || (interpolation == PXR_NS::UsdGeomTokens->uniform) || !primvar.HasAuthoredValue()) {
                continue;
            }
            const std::size_t stride = (std::size_t)std::max(1, primvar.GetElementSize());
            arrays.emplace_back(primvar.IsIndexed() ? primvar.GetIndicesAttr() : primvar.GetAttr(), stride);
        }
        // Any other array as long as the instances, such as a Priority Attribute, goes with them.
        std::unordered_set<PXR_NS::TfToken, PXR_NS::TfToken::HashFunctor> handled;
        for (const std::pair<PXR_NS::UsdAttribute, std::size_t>& array : arrays) {
            handled.insert(array.first.GetName());
        }
        handled.insert(PXR_NS::UsdGeomTokens->extent);
        handled.insert(PXR_NS::UsdGeomTokens->invisibleIds);
        handled.insert(PXR_NS::UsdGeomTokens->xformOpOrder);
        for (const PXR_NS::UsdAttribute& attribute : instancer.GetPrim().GetAuthoredAttributes()) {
            if (context.aborted && context.aborted()) {
                errorMessage->clear();

                return false;
            }
            const PXR_NS::TfToken& attributeName = attribute.GetName();
            if ((handled.find(attributeName) != handled.end()) || (attributeName.GetString().rfind("primvars:", 0) == 0)
                || !attribute.GetTypeName().IsArray() || !attribute.HasAuthoredValue() || !holdsOnePerInstance(instancer, attribute, edit)) {
                continue;
            }
            arrays.emplace_back(attribute, 1);
        }
    } else if (positions.HasAuthoredValue()) {
        arrays.emplace_back(positions, 1);
    }
    for (const std::pair<PXR_NS::UsdAttribute, std::size_t>& array : arrays) {
        if (context.aborted && context.aborted()) {
            errorMessage->clear();

            return false;
        }
        AuthoredAttribute authored;
        if (!editAttribute(instancer, array.first, edit, array.second, edit.removes, array.first == positions, context.aborted, &authored, errorMessage)) {
            return false;
        }
        solve->attributes.push_back(std::move(authored));
    }
    if (edit.removes && !edit.hasIds) {
        // Without ids the input's invisibleIds and inactiveIds name instances by index, so the
        // kept instances keep their old indices as ids.
        AuthoredAttribute kept;
        kept.prim = path;
        kept.name = PXR_NS::UsdGeomTokens->ids;
        kept.typeName = PXR_NS::SdfValueTypeNames->Int64Array;
        PXR_NS::VtInt64Array keptIds;
        keptIds.reserve(count - removedCount);
        for (std::size_t i = 0; i < count; ++i) {
            if (edit.keep[i]) {
                keptIds.push_back((std::int64_t)i);
            }
        }
        kept.hasDefault = true;
        kept.defaultValue = PXR_NS::VtValue(keptIds);
        solve->attributes.push_back(kept);
    }

    return true;
} // solveInstancer

U64
digestOf(const Solve& solve)
{
    ContentHasher hasher;
    hasher.appendU64(solve.attributes.size());
    for (const AuthoredAttribute& attribute : solve.attributes) {
        hasher.appendString(attribute.prim.GetString());
        hasher.appendString(attribute.name.GetString());
        hasher.appendString(attribute.typeName.GetAsToken().GetString());
        hasher.appendU64((U64)attribute.variability);
        hasher.appendString(attribute.interpolation.GetString());
        hasher.appendBool(attribute.hasDefault);
        if (attribute.hasDefault) {
            hasher.appendU64((U64)attribute.defaultValue.GetHash());
        }
        hasher.appendU64(attribute.samples.size());
        for (const std::pair<double, PXR_NS::VtValue>& sample : attribute.samples) {
            hasher.appendDouble(sample.first);
            hasher.appendU64((U64)sample.second.GetHash());
        }
    }
    hasher.appendU64(solve.removals.size());
    for (const InstanceAuthoring::Removal& removal : solve.removals) {
        hasher.appendU64(removal.digest);
    }

    return hasher.finalize();
}

bool
authorSolve(const SceneLayerEdit& edit,
            const Solve& solve,
            std::string* errorMessage)
{
    PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, errorMessage);
    if (!stage) {
        if (errorMessage->empty()) {
            *errorMessage = EffectInstance::tr("USD could not open the node's layer.").toStdString();
        }

        return false;
    }
    for (const AuthoredAttribute& attribute : solve.attributes) {
        const PXR_NS::UsdPrim prim = stage->OverridePrim(attribute.prim);
        PXR_NS::UsdAttribute target;
        if (prim) {
            if (attribute.interpolation.IsEmpty()) {
                target = prim.CreateAttribute(attribute.name, attribute.typeName, false, attribute.variability);
            } else {
                const std::string primvarName = attribute.name.GetString().substr(std::string("primvars:").size());
                target = PXR_NS::UsdGeomPrimvarsAPI(prim).CreatePrimvar(PXR_NS::TfToken(primvarName), attribute.typeName, attribute.interpolation).GetAttr();
            }
        }
        bool ok = bool(target);
        if (ok && attribute.hasDefault) {
            ok = target.Set(attribute.defaultValue);
        }
        for (std::size_t i = 0; ok && (i < attribute.samples.size()); ++i) {
            ok = target.Set(attribute.samples[i].second, PXR_NS::UsdTimeCode(attribute.samples[i].first));
        }
        if (!ok) {
            *errorMessage = EffectInstance::tr("USD could not author %1 on %2.")
                                .arg(QString::fromStdString(attribute.name.GetString()))
                                .arg(QString::fromStdString(attribute.prim.GetString()))
                                .toStdString();

            return false;
        }
    }

    return InstanceAuthoring::authorRemovals(edit, solve.removals, errorMessage);
}

template <typename E>
E
choiceOf(const KnobChoicePtr& knob,
         E fallback,
         int last)
{
    if (!knob) {
        return fallback;
    }
    const int value = knob->getValue();

    return ((value >= 0) && (value <= last)) ? (E)value : fallback;
}
} // anonymous namespace

struct USDInstanceOverlap::SolveCache {
    mutable std::mutex mutex;
    U64 key = 0;
    SolvePtr solve;
    U64 solveCount = 0;
};

USDInstanceOverlap::USDInstanceOverlap(NodePtr node)
    : NativeEffectBase(node)
    , _solveCache(new SolveCache)
{
}

USDInstanceOverlap::~USDInstanceOverlap()
{
}

U64
USDInstanceOverlap::getSolveCount() const
{
    std::lock_guard<std::mutex> lock(_solveCache->mutex);

    return _solveCache->solveCount;
}

const NodeSpec*
USDInstanceOverlap::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDInstanceOverlap::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    const auto addChoice = [this, &page](const QString& label,
                                         const char* name,
                                         const std::vector<ChoiceOption>& options,
                                         int defaultValue,
                                         const QString& toolTip) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->populateChoices(options);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    const auto option = [](const char* id,
                           const QString& label,
                           const QString& toolTip) {
        return ChoiceOption(id, label.toStdString(), toolTip.toStdString());
    };
    const auto addString = [this, &page](const QString& label,
                                         const char* name,
                                         const std::string& defaultValue,
                                         const QString& toolTip) {
        KnobStringPtr knob = createKnob<KnobString>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    const auto addInt = [this, &page](const QString& label,
                                      const char* name,
                                      int defaultValue,
                                      int displayMaximum,
                                      const QString& toolTip) {
        KnobIntPtr knob = createKnob<KnobInt>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setMinimum(0);
        knob->setDisplayMinimum(0);
        knob->setDisplayMaximum(displayMaximum);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };

    _instancer.create(this, page, kUSDInstanceOverlapParamInstancer, tr("Instancer"),
                      tr("The point instancers whose overlapping instances are removed or pushed apart. Each one is solved on its "
                         "own: instances of different instancers never collide."));

    _shape = addChoice(tr("Shape"), kUSDInstanceOverlapParamShape,
                       { option("orientedBox", tr("Oriented Box"), tr("The prototype's bounding box, turned and scaled with the instance.")),
                         option("sphere", tr("Sphere"), tr("The sphere around the prototype's bounding box, scaled by the instance's largest "
                                                           "scale.")),
                         option("footprint", tr("Footprint"), tr("A circle across the Up Axis around the instance's bounds, ignoring "
                                                                 "height, for spacing canopies.")),
                         option("convexHull", tr("Convex Hull"), tr("The convex hull of the prototype's bounding box corners, turned and "
                                                                    "scaled with the instance.")) },
                       (int)InstanceOverlap::Shape::OrientedBox,
                       tr("The shape each instance is tested with, from its prototype's bounds. Every prototype uses the same one."));

    KnobDoublePtr padding = createKnob<KnobDouble>(tr("Padding"));
    padding->setName(kUSDInstanceOverlapParamPadding);
    padding->setHintToolTip(tr("How far apart instances must stay, in world units. Instances closer than this overlap."));
    padding->setDefaultValue(0.);
    padding->setMinimum(0.);
    padding->setDisplayMinimum(0.);
    padding->setDisplayMaximum(1.);
    padding->setAnimationEnabled(false);
    page->addKnob(padding);
    _padding = padding;

    _upAxis = addChoice(tr("Up Axis"), kUSDInstanceOverlapParamUpAxis,
                        { option("x", tr("X"), tr("+X is up.")),
                          option("y", tr("Y"), tr("+Y is up.")),
                          option("z", tr("Z"), tr("+Z is up.")) },
                        (int)InstanceOverlap::UpAxis::Y,
                        tr("With Footprint: the world axis height is measured along, which footprints ignore."));

    _mode = addChoice(tr("Mode"), kUSDInstanceOverlapParamMode,
                      { option("remove", tr("Remove"), tr("Keeps instances in Priority order and removes each one that overlaps an "
                                                          "instance already kept.")),
                        option("push", tr("Push"), tr("Moves overlapping instances apart, onto the Collision Pattern prims when it is "
                                                      "set. Instances still overlapping after Iterations are handled by Leftover "
                                                      "Action.")) },
                      (int)InstanceOverlap::Mode::Remove,
                      tr("What happens to overlapping instances."));

    _priority = addChoice(tr("Priority"), kUSDInstanceOverlapParamPriority,
                          { option("random", tr("Random"), tr("An order drawn from the Seed.")),
                            option("ascending", tr("Attribute Ascending"), tr("Smallest Priority Attribute first.")),
                            option("descending", tr("Attribute Descending"), tr("Largest Priority Attribute first, so with scales the "
                                                                                "biggest instances win.")) },
                          (int)InstanceOverlap::Priority::Random,
                          tr("The order instances are kept in when two overlap: the first one wins."));

    _priorityAttribute = addString(tr("Priority Attribute"), kUSDInstanceOverlapParamPriorityAttribute, "scales",
                                   tr("The instancer attribute, or primvar without its primvars: prefix, the Attribute priorities sort "
                                      "by. It needs one number or vector per instance; vectors sort by their length."));

    _seed = addInt(tr("Seed"), kUSDInstanceOverlapParamSeed, 0, 100,
                   tr("Changes the Random priority and the direction Push separates instances on the same spot."));

    _iterations = addInt(tr("Iterations"), kUSDInstanceOverlapParamIterations, 10, 100,
                         tr("With Push: how many rounds of separation run at most. More separates denser layouts, and is slower."));

    _leftoverAction = addChoice(tr("Leftover Action"), kUSDInstanceOverlapParamLeftoverAction,
                                { option("remove", tr("Remove"), tr("Removes them in Priority order, as Remove does.")),
                                  option("keep", tr("Keep"), tr("Keeps them all, overlapping.")) },
                                (int)InstanceOverlap::LeftoverAction::Remove,
                                tr("With Push: what happens to instances still overlapping after the last iteration."));

    KnobBoolPtr hideInstead = createKnob<KnobBool>(tr("Hide Instead"));
    hideInstead->setName(kUSDInstanceOverlapParamHideInstead);
    hideInstead->setHintToolTip(tr("Hides the removed instances through the instancer's invisibleIds instead of taking them out "
                                   "of its arrays, so they can be shown again downstream."));
    hideInstead->setDefaultValue(false);
    hideInstead->setAnimationEnabled(false);
    page->addKnob(hideInstead);
    _hideInstead = hideInstead;

    _outputGroup = addString(tr("Output Group"), kUSDInstanceOverlapParamOutputGroup, std::string(),
                             tr("Blank removes or hides the losing instances. A name keeps every instance and authors a per-instance "
                                "int primvar of that name, 1 on the removed and pushed instances, to inspect downstream."));

    _collisionPattern.create(this, page, kUSDInstanceOverlapParamCollisionPattern, tr("Collision Pattern"),
                             tr("With Push: the prims pushed instances are moved back onto, to the closest point of their meshes, "
                                "such as the ground they were scattered on. Blank leaves pushed instances where the separation put "
                                "them. The instancer's own instances are never hit."));

    _collisionPurpose = addChoice(tr("Collision Purpose"), kUSDInstanceOverlapParamCollisionPurpose,
                                  { option("default", tr("Default"), tr("Default and render geometry.")),
                                    option("render", tr("Render"), tr("Render geometry, and proxy geometry where there is no render "
                                                                      "geometry.")),
                                    option("proxy", tr("Proxy"), tr("Proxy geometry, and render geometry where there is no proxy "
                                                                    "geometry.")) },
                                  (int)eCollisionPurposeDefault,
                                  tr("Which geometry gives the prototype bounds and is hit by Collision Pattern. Default-purpose "
                                     "geometry is always used; guides never are."));

    updateVisibility();
} // USDInstanceOverlap::initializeKnobs

void
USDInstanceOverlap::updateVisibility()
{
    const KnobChoicePtr shape = _shape.lock();
    const KnobChoicePtr mode = _mode.lock();
    const KnobChoicePtr priority = _priority.lock();
    if (!shape || !mode || !priority) {
        return;
    }
    const bool push = mode->getValue() == (int)InstanceOverlap::Mode::Push;
    if (const KnobChoicePtr upAxis = _upAxis.lock()) {
        upAxis->setSecret(shape->getValue() != (int)InstanceOverlap::Shape::Footprint);
    }
    if (const KnobStringPtr attribute = _priorityAttribute.lock()) {
        attribute->setSecret(priority->getValue() == (int)InstanceOverlap::Priority::Random);
    }
    if (const KnobIntPtr iterations = _iterations.lock()) {
        iterations->setSecret(!push);
    }
    if (const KnobChoicePtr leftover = _leftoverAction.lock()) {
        leftover->setSecret(!push);
    }
    if (const KnobStringPtr collision = _collisionPattern.getKnob()) {
        collision->setSecret(!push);
    }
}

void
USDInstanceOverlap::onKnobsLoaded()
{
    updateVisibility();
}

bool
USDInstanceOverlap::knobChanged(KnobI* k,
                                ValueChangedReasonEnum /*reason*/,
                                ViewSpec /*view*/,
                                double /*time*/,
                                bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr shape = _shape.lock();
    const KnobChoicePtr mode = _mode.lock();
    const KnobChoicePtr priority = _priority.lock();
    if ((shape && (k == shape.get())) || (mode && (k == mode.get())) || (priority && (k == priority.get()))) {
        updateVisibility();

        return true;
    }

    return false;
}

StatusEnum
USDInstanceOverlap::renderScene(const SceneRenderActionArgs& args,
                                ScenePayload* outputScene,
                                std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    const auto fail = [this, errorMessage]() {
        // Aborted solves leave it empty.
        if (!errorMessage->empty()) {
            setPersistentMessage(eMessageTypeError, *errorMessage);
        }

        return eStatusFailed;
    };
    const auto joined = [](const std::vector<std::string>& sentences) {
        std::string text;
        for (const std::string& sentence : sentences) {
            if (!text.empty()) {
                text += '\n';
            }
            text += sentence;
        }

        return text;
    };
    const auto passThrough = [this, &upstream, outputScene](const std::string& warning) {
        *outputScene = upstream;
        if (warning.empty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, warning);
        }

        return eStatusOK;
    };

    // Taken before any knob is read, so that an edit meanwhile leaves the layer unmemoized.
    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return fail();
    }
    const KnobDoublePtr paddingKnob = _padding.lock();
    const KnobStringPtr priorityAttributeKnob = _priorityAttribute.lock();
    const KnobIntPtr seedKnob = _seed.lock();
    const KnobIntPtr iterationsKnob = _iterations.lock();
    const KnobBoolPtr hideInsteadKnob = _hideInstead.lock();
    const KnobStringPtr outputGroupKnob = _outputGroup.lock();
    if (!paddingKnob || !priorityAttributeKnob || !seedKnob || !iterationsKnob || !hideInsteadKnob || !outputGroupKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }
    OverlapSettings settings;
    settings.shape = choiceOf(_shape.lock(), settings.shape, (int)InstanceOverlap::Shape::ConvexHull);
    settings.upAxis = choiceOf(_upAxis.lock(), settings.upAxis, (int)InstanceOverlap::UpAxis::Z);
    settings.mode = choiceOf(_mode.lock(), settings.mode, (int)InstanceOverlap::Mode::Push);
    settings.priority = choiceOf(_priority.lock(), settings.priority, (int)InstanceOverlap::Priority::Descending);
    settings.leftoverAction = choiceOf(_leftoverAction.lock(), settings.leftoverAction, (int)InstanceOverlap::LeftoverAction::Keep);
    settings.purpose = choiceOf(_collisionPurpose.lock(), settings.purpose, (int)eCollisionPurposeProxy);
    settings.padding = paddingKnob->getValue();
    settings.priorityAttribute = priorityAttributeKnob->getValue();
    settings.seed = seedKnob->getValue();
    settings.iterations = iterationsKnob->getValue();
    settings.hideInstead = hideInsteadKnob->getValue();
    settings.outputGroup = outputGroupKnob->getValue();
    if (!settings.outputGroup.empty() && !PXR_NS::SdfPath::IsValidNamespacedIdentifier(settings.outputGroup)) {
        *errorMessage = tr("Output Group \"%1\" is not a valid primvar name.").arg(QString::fromStdString(settings.outputGroup)).toStdString();

        return fail();
    }
    if ((settings.priority != InstanceOverlap::Priority::Random) && settings.priorityAttribute.empty()) {
        *errorMessage = tr("Priority Attribute is empty. Name the instancer attribute to sort by, or set Priority to Random.").toStdString();

        return fail();
    }

    const std::string pattern = _instancer.getExpression();
    const std::string collisionPattern = (settings.mode == InstanceOverlap::Mode::Push) ? _collisionPattern.getExpression() : std::string();
    PrimSelector::Reach patternReach;
    PrimSelector::Reach collisionReach;
    if (!PrimSelector::getReach(pattern, &patternReach, errorMessage)) {
        return fail();
    }
    const bool collides = !PrimSelector::isBlank(collisionPattern);
    if (collides && !PrimSelector::getReach(collisionPattern, &collisionReach, errorMessage)) {
        return fail();
    }
    if (upstream.isEmpty() || PrimSelector::isBlank(pattern)) {
        return passThrough(std::string());
    }

    ContentHasher keyHasher;
    keyHasher.appendU64(layerKey.nodeDigest);
    keyHasher.appendDouble(layerKey.firstFrame);
    keyHasher.appendDouble(layerKey.lastFrame);
    keyHasher.appendDouble(layerKey.framesPerSecond);
    keyHasher.appendU64(upstream.getContentHash());
    keyHasher.appendDouble(upstream.getMetadata().timeCodesPerSecond);
    keyHasher.appendBool(args.context.includesEverything());
    if (!args.context.includesEverything()) {
        keyHasher.appendU64(args.context.loadSet->getHash());
    }
    const U64 solveKey = keyHasher.finalize();
    SolvePtr solve;
    {
        std::lock_guard<std::mutex> lock(_solveCache->mutex);
        if (_solveCache->solve && (_solveCache->key == solveKey)) {
            solve = _solveCache->solve;
        }
    }
    if (solve) {
        if (args.context.reach) {
            args.context.reach->add(solve->loadReach);
        }
    } else {
        {
            std::lock_guard<std::mutex> lock(_solveCache->mutex);
            ++_solveCache->solveCount;
        }
        SceneQueryPool::Lease lease;
        SceneNodeAuthoring::PatternMatches found;
        const SceneNodeAuthoring::PatternFilter isInstancer = [](const PXR_NS::UsdPrim& prim) {
            return prim.IsA<PXR_NS::UsdGeomPointInstancer>();
        };
        if (!SceneNodeAuthoring::matchPattern(&_instancerMatches, upstream, pattern, args.context, 0, isInstancer, &lease, &found, errorMessage)) {
            return fail();
        }
        SceneNodeAuthoring::PatternMatches collisionFound;
        if (collides && !SceneNodeAuthoring::matchPattern(&_collisionMatches, upstream, collisionPattern, args.context, 0, SceneNodeAuthoring::PatternFilter(), &lease, &collisionFound, errorMessage)) {
            return fail();
        }
        if (!lease.isValid()) {
            lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
        }
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }

            return fail();
        }

        std::shared_ptr<Solve> fresh = std::make_shared<Solve>();
        const double framesPerSecond = layerKey.framesPerSecond;
        SolveContext context;
        context.settings = &settings;
        context.frameToTime = [&upstream, framesPerSecond](double frame) {
            return SceneOps::frameToTimeCode(upstream, frame, framesPerSecond);
        };
        context.time = PXR_NS::UsdTimeCode(context.frameToTime(layerKey.firstFrame));
        SceneLayerEdit range;
        range.firstFrame = layerKey.firstFrame;
        range.lastFrame = layerKey.lastFrame;
        context.frames = SceneNodeAuthoring::getSampleFrames(range);
        context.aborted = [this]() {
            return aborted();
        };
        PXR_NS::UsdGeomBBoxCache preferredBounds(context.time, purposesOf(settings.purpose, false), true);
        PXR_NS::UsdGeomBBoxCache fallbackBounds(context.time, purposesOf(settings.purpose, true), true);
        context.preferredBounds = &preferredBounds;
        context.fallbackBounds = &fallbackBounds;
        if (collides && !collisionFound.paths.empty()) {
            context.caster = SceneRayCaster::get(stage, context.time, casterPurposeOf(settings.purpose));
            context.casterFilter.include = collisionFound.paths;
        }

        std::vector<std::string> readPaths;
        for (const PXR_NS::SdfPath& path : found.paths) {
            readPaths.push_back(pathText(path));
            if (!solveInstancer(stage, path, context, fresh.get(), &readPaths, errorMessage)) {
                return fail();
            }
        }
        if (found.paths.empty()) {
            fresh->warnings.push_back(SceneNodeAuthoring::describeNoMatch(pattern, found, tr("the scene is passed through unchanged").toStdString()));
        }
        if (collides && collisionFound.paths.empty()) {
            fresh->warnings.push_back(SceneNodeAuthoring::describeNoMatch(collisionPattern, collisionFound, tr("pushed instances are not moved back onto it").toStdString()));
        }
        readPaths.insert(readPaths.end(), patternReach.prefixes.begin(), patternReach.prefixes.end());
        if (collides) {
            readPaths.insert(readPaths.end(), collisionReach.prefixes.begin(), collisionReach.prefixes.end());
        }
        std::sort(readPaths.begin(), readPaths.end());
        readPaths.erase(std::unique(readPaths.begin(), readPaths.end()), readPaths.end());
        fresh->loadReach = SceneOps::getLoadReach(stage, readPaths);
        if (args.context.reach) {
            args.context.reach->add(fresh->loadReach);
        }
        fresh->digest = digestOf(*fresh);
        solve = fresh;
        SceneLayerMemo::Key keyNow;
        std::string ignored;
        if (getSceneLayerKey(SceneLayerReads(), &keyNow, &ignored) && (keyNow == layerKey)) {
            std::lock_guard<std::mutex> lock(_solveCache->mutex);
            _solveCache->key = solveKey;
            _solveCache->solve = solve;
        }
    }

    const std::string warning = joined(solve->warnings);
    if (solve->authorsNothing()) {
        return passThrough(warning);
    }
    const SceneLayerMemo::AuthorFunc author = [solve](const SceneLayerEdit& edit,
                                                      std::string* error) {
        return authorSolve(edit, *solve, error);
    };
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(solve->digest);
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = true;
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        return fail();
    }
    if (warning.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warning);
    }

    return eStatusOK;
} // USDInstanceOverlap::renderScene

NATRON_NAMESPACE_EXIT
