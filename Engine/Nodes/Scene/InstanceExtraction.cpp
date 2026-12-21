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
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <QString>

#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Nodes/Scene/SceneKindWalk.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"

// Visiting a value instantiates the visitor for every type it can hold.
#include <pxr/base/gf/dualQuatd.h>
#include <pxr/base/gf/dualQuatf.h>
#include <pxr/base/gf/dualQuath.h>
#include <pxr/base/gf/matrix2f.h>
#include <pxr/base/gf/matrix3f.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/vt/visitValue.h>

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
        // Those the first frame does not have, which no index of that frame names.
        std::int64_t later = 0;

        bool isEmpty() const
        {
            return ranges.empty() && (later == 0);
        }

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
            if (ranges.empty()) {
                return EffectInstance::tr("%1 instances of %2 that appear later").arg(QString::number(later), toQString(instancer));
            }
            QString text = QString::fromStdString(InstanceSelector::format(entry));
            if (rest) {
                text = EffectInstance::tr("%1 and %2 more").arg(text, QString::number(rest));
            }

            return later ? EffectInstance::tr("%1 and %2 that appear later").arg(text, QString::number(later)) : text;
        }
    };

    // Where the prims extracted from one instancer go.
    struct Destination {
        PXR_NS::SdfPath parent;
        // The deepest prim the input has on the way to parent. Invalid for none.
        PXR_NS::UsdPrim deepest;
        bool parentExists = false;
        // At each frame, or a single one when it does not vary.
        std::vector<PXR_NS::GfMatrix4d> worldToParent;
        bool singular = false;
    };

    // Whether matrix has no usable inverse, whatever its scale.
    bool
    isSingular(const PXR_NS::GfMatrix4d& matrix)
    {
        const double scale = matrix.GetRow3(0).GetLength() * matrix.GetRow3(1).GetLength() * matrix.GetRow3(2).GetLength();

        return !(std::abs(matrix.GetDeterminant3()) > 1e-12 * scale);
    }

    bool
    worldTransformVaries(const PXR_NS::UsdPrim& prim,
                         PXR_NS::UsdGeomXformCache* xformCache)
    {
        for (PXR_NS::UsdPrim p = prim; p && !p.IsPseudoRoot(); p = p.GetParent()) {
            if (xformCache->TransformMightBeTimeVarying(p)) {
                return true;
            }
        }

        return false;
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
                    const std::vector<PXR_NS::UsdTimeCode>& times,
                    PathSet* defined,
                    std::vector<PXR_NS::SdfPath>* xforms,
                    Destination* destination,
                    std::string* errorMessage)
    {
        destination->parent = parent;
        PXR_NS::UsdPrim& deepest = destination->deepest;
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
        PXR_NS::UsdGeomXformCache xformCache(times.front());
        const std::size_t count = (deepest && worldTransformVaries(deepest, &xformCache)) ? times.size() : 1;
        for (std::size_t f = 0; f < count; ++f) {
            xformCache.SetTime(times[f]);
            const PXR_NS::GfMatrix4d parentToWorld = deepest ? xformCache.GetLocalToWorldTransform(deepest) : PXR_NS::GfMatrix4d(1.);
            destination->singular = destination->singular || isSingular(parentToWorld);
            destination->worldToParent.push_back(parentToWorld.GetInverse());
        }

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
            // At the current time.
            PXR_NS::GfMatrix4d transform = PXR_NS::GfMatrix4d(1.);
            PXR_NS::UsdGeomXformable xformable;
            bool varies = false;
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

        void setTime(PXR_NS::UsdTimeCode time)
        {
            _time = time;
            for (Entry& entry : _entries) {
                if (entry.varies) {
                    readTransform(&entry);
                }
            }
        }

        // Whether the own transform of a prototype read so far does.
        bool isVarying() const
        {
            return std::any_of(_entries.begin(), _entries.end(), [](const Entry& entry) { return entry.varies; });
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
                entry->xformable = xformable;
                entry->varies = xformable.TransformMightBeTimeVarying();
                readTransform(entry);
            }
            Prototype prototype;
            prototype.path = path;
            prototype.needsXformType = !xformable;
            prototype.instanceable = prim.IsInstanceable();
            _extraction->prototypes.push_back(prototype);
        }

        void readTransform(Entry* entry) const
        {
            bool resetsXformStack = false;
            entry->xformable.GetLocalTransformation(&entry->transform, &resetsXformStack, _time);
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

    struct TrackedInstance {
        std::int64_t id = 0;
        // What its extracted prim is named after.
        std::int64_t number = 0;
        // Not among the instances of the first frame.
        bool later = false;
        // Its position in the arrays of the current frame, or -1 when it does not exist there.
        std::int64_t index = -1;
        // Where it exists first.
        int prototypeNumber = 0;
        bool existed = false;
        bool changesPrototype = false;
        bool drawn = false;
        // In Extraction::prims. Valid only when extracted.
        std::size_t prim = 0;
        bool extracted = false;
    };

    // Follows the instances to extract from one instancer by id. Of instances sharing an id, the
    // first stays the first.
    class InstanceTracker {
    public:
        std::vector<TrackedInstance> instances;

        InstanceTracker(const InstanceSelector::Selection& selection,
                        bool all)
            : _all(all)
        {
            if (all) {
                return;
            }
            for (const InstanceSelector::IndexRange& range : selection.indices) {
                for (std::int64_t i = range.first; i <= range.last; ++i) {
                    add(selection.getId(i), i, false);
                }
            }
            sortById();
        }

        // Moves on to a frame with count instances. ids is empty when none are authored.
        void update(const PXR_NS::VtInt64Array& ids,
                    std::int64_t count)
        {
            std::vector<std::pair<std::int64_t, std::int64_t>> present;
            present.reserve((std::size_t)count);
            for (std::int64_t i = 0; i < count; ++i) {
                present.push_back(std::make_pair(ids.empty() ? i : ids.cdata()[i], i));
            }
            if (!std::is_sorted(present.begin(), present.end())) {
                std::sort(present.begin(), present.end());
            }

            std::vector<std::pair<std::int64_t, std::int64_t>> others;
            std::size_t p = 0;
            for (std::size_t k : _byId) {
                TrackedInstance& instance = instances[k];
                for (; (p < present.size()) && (present[p].first < instance.id); ++p) {
                    others.push_back(std::make_pair(present[p].second, present[p].first));
                }
                const bool exists = (p < present.size()) && (present[p].first == instance.id);
                instance.index = exists ? present[p++].second : -1;
            }
            for (; p < present.size(); ++p) {
                others.push_back(std::make_pair(present[p].second, present[p].first));
            }
            std::sort(others.begin(), others.end());
            if (!_all) {
                // Removing an id removes every instance that has it.
                const auto left = std::remove_if(others.begin(), others.end(), [this](const std::pair<std::int64_t, std::int64_t>& other) { return !follows(other.second); });
                _leavesSome = _leavesSome || (left != others.end());
                others.erase(left, others.end());
            }
            for (const std::pair<std::int64_t, std::int64_t>& born : others) {
                add(born.second, _updated ? _next++ : born.first, _updated);
                instances.back().index = born.first;
            }
            if (!others.empty()) {
                sortById();
            }
            if (!_updated) {
                _next = count;
                _updated = true;
            }
        }

        // Whether a frame so far had instances other than those followed.
        bool leavesSome() const
        {
            return _leavesSome;
        }

    private:
        void add(std::int64_t id,
                 std::int64_t number,
                 bool later)
        {
            TrackedInstance instance;
            instance.id = id;
            instance.number = number;
            instance.later = later;
            _byId.push_back(instances.size());
            instances.push_back(instance);
        }

        bool follows(std::int64_t id) const
        {
            const auto found = std::lower_bound(_byId.begin(), _byId.end(), id, [this](std::size_t k, std::int64_t value) { return instances[k].id < value; });

            return (found != _byId.end()) && (instances[*found].id == id);
        }

        void sortById()
        {
            std::sort(_byId.begin(), _byId.end(), [this](std::size_t a, std::size_t b) {
                return std::make_pair(instances[a].id, a) < std::make_pair(instances[b].id, b);
            });
        }

        bool _all;
        bool _updated = false;
        // The number of the next instance born.
        std::int64_t _next = 0;
        bool _leavesSome = false;
        std::vector<std::size_t> _byId;
    };

    // Takes some consecutive elements out of an array value. Empty for a type it does not know.
    struct ElementReader {
        std::size_t begin;
        std::size_t count;
        bool scalar;

        template <typename T>
        PXR_NS::VtValue operator()(const PXR_NS::VtArray<T>& values) const
        {
            const T* first = values.cdata() + begin;

            return scalar ? PXR_NS::VtValue(T(*first)) : PXR_NS::VtValue(PXR_NS::VtArray<T>(first, first + count));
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

    // The part of attribute's value at frame number f that belongs to the instance at element.
    PXR_NS::VtValue
    readElement(const CarriedAttribute& attribute,
                std::size_t f,
                std::int64_t element)
    {
        const PXR_NS::VtValue& values = attribute.values[(attribute.values.size() > 1) ? f : 0];
        const ElementReader reader = { (std::size_t)element * attribute.perInstance, attribute.perInstance, attribute.scalar };

        return PXR_NS::VtVisitValue(values, reader);
    }

    // A relative asset path means nothing in the layer the value is authored on.
    void
    resolveAssetPaths(PXR_NS::VtValue* value)
    {
        const auto resolve = [](const PXR_NS::SdfAssetPath& path) {
            return path.GetResolvedPath().empty() ? path : PXR_NS::SdfAssetPath(path.GetResolvedPath());
        };
        if (value->IsHolding<PXR_NS::SdfAssetPath>()) {
            *value = resolve(value->UncheckedGet<PXR_NS::SdfAssetPath>());
        } else if (value->IsHolding<PXR_NS::VtArray<PXR_NS::SdfAssetPath>>()) {
            PXR_NS::VtArray<PXR_NS::SdfAssetPath> paths = value->UncheckedGet<PXR_NS::VtArray<PXR_NS::SdfAssetPath>>();
            for (PXR_NS::SdfAssetPath& path : paths) {
                path = resolve(path);
            }
            *value = paths;
        }
    }

    // Makes equal neighbours share their storage, and leaves a single value when all are equal.
    void
    shareEqualValues(std::vector<PXR_NS::VtValue>* values)
    {
        bool varies = false;
        for (std::size_t i = 1; i < values->size(); ++i) {
            if ((*values)[i] == (*values)[i - 1]) {
                (*values)[i] = (*values)[i - 1];
            } else {
                varies = true;
            }
        }
        if (!varies && !values->empty()) {
            values->resize(1);
        }
    }

    // A primvar that applies to an instancer.
    struct CarriedPrimvar {
        PXR_NS::UsdGeomPrimvar primvar;
        // From a prim above the instancer.
        bool inherited = false;
        // The primvar, and its indices when they are kept.
        std::vector<CarriedAttribute> attributes;
        bool usable = true;
    };

    std::vector<CarriedPrimvar>
    readPrimvars(const PXR_NS::UsdPrim& instancer,
                 const std::vector<PXR_NS::UsdTimeCode>& times,
                 bool scalarPrimvars)
    {
        std::vector<CarriedPrimvar> carried;
        for (const PXR_NS::UsdGeomPrimvar& primvar : PXR_NS::UsdGeomPrimvarsAPI(instancer).FindPrimvarsWithInheritance()) {
            if (!primvar.HasValue()) {
                continue;
            }
            CarriedPrimvar one;
            one.primvar = primvar;
            one.inherited = primvar.GetAttr().GetPrim() != instancer;
            const PXR_NS::TfToken interpolation = primvar.GetInterpolation();
            const bool whole = (interpolation == PXR_NS::UsdGeomTokens->constant) || (interpolation == PXR_NS::UsdGeomTokens->uniform);
            const std::size_t count = primvar.ValueMightBeTimeVarying() ? times.size() : 1;

            CarriedAttribute attribute;
            attribute.name = primvar.GetName();
            attribute.typeName = primvar.GetTypeName();
            attribute.elementSize = primvar.HasAuthoredElementSize() ? primvar.GetElementSize() : 0;
            attribute.colorSpace = primvar.GetAttr().HasColorSpace() ? primvar.GetAttr().GetColorSpace() : PXR_NS::TfToken();
            if (!whole) {
                attribute.perInstance = (std::size_t)std::max(1, primvar.GetElementSize());
                attribute.scalar = scalarPrimvars && (attribute.elementSize == 0);
                if (attribute.scalar) {
                    attribute.typeName = attribute.typeName.GetScalarType();
                }
            }
            CarriedAttribute indices;
            indices.name = PXR_NS::TfToken(attribute.name.GetString() + ":indices");
            indices.typeName = PXR_NS::SdfValueTypeNames->IntArray;
            indices.isIndices = true;
            const bool indexed = whole && primvar.IsIndexed();
            for (std::size_t f = 0; f < count; ++f) {
                PXR_NS::VtValue value;
                if (whole) {
                    primvar.Get(&value, times[f]);
                } else {
                    primvar.ComputeFlattened(&value, times[f]);
                }
                resolveAssetPaths(&value);
                attribute.values.push_back(value);
                if (indexed) {
                    PXR_NS::VtIntArray read;
                    primvar.GetIndices(&read, times[f]);
                    indices.values.push_back(PXR_NS::VtValue(read));
                }
            }
            if (whole) {
                const auto isEmpty = [](const PXR_NS::VtValue& value) { return value.IsEmpty(); };
                const auto first = std::find_if_not(attribute.values.begin(), attribute.values.end(), isEmpty);
                if (first == attribute.values.end()) {
                    continue;
                }
                std::fill(attribute.values.begin(), first, PXR_NS::VtValue(*first));
                for (std::size_t f = 1; f < attribute.values.size(); ++f) {
                    if (attribute.values[f].IsEmpty()) {
                        attribute.values[f] = attribute.values[f - 1];
                    }
                }
            }
            shareEqualValues(&attribute.values);
            one.attributes.push_back(attribute);
            if (indexed) {
                shareEqualValues(&indices.values);
                one.attributes.push_back(indices);
            }
            carried.push_back(one);
        }

        return carried;
    }

    // Marks as unusable what does not have the elements for count instances at frame number f.
    void
    checkElements(std::size_t f,
                  std::int64_t count,
                  std::vector<CarriedPrimvar>* carried)
    {
        if (count == 0) {
            return;
        }
        for (CarriedPrimvar& one : *carried) {
            const CarriedAttribute& attribute = one.attributes.front();
            if (attribute.perInstance == 0) {
                continue;
            }
            const PXR_NS::VtValue& values = attribute.values[(attribute.values.size() > 1) ? f : 0];
            one.usable = one.usable && values.IsArrayValued() && (values.GetArraySize() == (std::size_t)count * attribute.perInstance)
                && !readElement(attribute, f, 0).IsEmpty();
        }
    }

    bool
    bindsMaterial(const PXR_NS::UsdPrim& prim)
    {
        for (const PXR_NS::UsdRelationship& relationship : prim.GetAuthoredRelationships()) {
            if (PXR_NS::TfStringStartsWith(relationship.GetName().GetString(), PXR_NS::UsdShadeTokens->materialBinding.GetString())) {
                return true;
            }
        }

        return false;
    }

    // The materials prim resolves to. What it was read from goes to readPaths.
    std::vector<MaterialBinding>
    readMaterials(const PXR_NS::UsdPrim& prim,
                  std::vector<std::string>* readPaths)
    {
        for (PXR_NS::UsdPrim p = prim; p && !p.IsPseudoRoot(); p = p.GetParent()) {
            for (const PXR_NS::UsdRelationship& relationship : p.GetAuthoredRelationships()) {
                if (!PXR_NS::TfStringStartsWith(relationship.GetName().GetString(), PXR_NS::UsdShadeTokens->materialBinding.GetString())) {
                    continue;
                }
                PXR_NS::SdfPathVector targets;
                relationship.GetTargets(&targets);
                for (const PXR_NS::SdfPath& target : targets) {
                    readPaths->push_back(target.GetPrimPath().GetString());
                }
            }
        }

        std::vector<MaterialBinding> bindings;
        const PXR_NS::UsdShadeMaterialBindingAPI api(prim);
        for (const PXR_NS::TfToken& purpose : { PXR_NS::UsdShadeTokens->allPurpose, PXR_NS::UsdShadeTokens->preview, PXR_NS::UsdShadeTokens->full }) {
            PXR_NS::UsdRelationship relationship;
            const PXR_NS::UsdShadeMaterial material = api.ComputeBoundMaterial(purpose, &relationship);
            // A purpose without a binding of its own falls back to the one for all purposes.
            if (!material || (!bindings.empty() && (bindings.front().material == material.GetPath()))) {
                continue;
            }
            MaterialBinding binding;
            binding.relationship = purpose.IsEmpty() ? PXR_NS::UsdShadeTokens->materialBinding
                                                     : PXR_NS::TfToken(PXR_NS::UsdShadeTokens->materialBinding.GetString() + ":" + purpose.GetString());
            binding.material = material.GetPath();
            if (PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(relationship) == PXR_NS::UsdShadeTokens->strongerThanDescendants) {
                binding.strength = PXR_NS::UsdShadeTokens->strongerThanDescendants;
            }
            bindings.push_back(binding);
        }

        return bindings;
    }

    // Turns the frames a prim's instance is drawn at into what to author over the prototype's own
    // visibility, which the authored one replaces.
    void
    applyPrototypeVisibility(const PXR_NS::UsdPrim& prototype,
                             const std::vector<PXR_NS::UsdTimeCode>& times,
                             const std::vector<ExtractedPrim*>& prims)
    {
        const PXR_NS::UsdAttribute attribute = prototype.GetAttribute(PXR_NS::UsdGeomTokens->visibility);
        const bool varies = attribute && attribute.ValueMightBeTimeVarying();
        std::vector<bool> shown;
        for (std::size_t f = 0; f < (varies ? times.size() : 1); ++f) {
            PXR_NS::TfToken visibility;
            shown.push_back(!attribute || !attribute.Get(&visibility, times[f]) || (visibility != PXR_NS::UsdGeomTokens->invisible));
        }
        for (ExtractedPrim* prim : prims) {
            std::vector<bool>& visible = prim->visible;
            if (visible.empty()) {
                // A single frame is all that is wanted of the prototype's animation too.
                if (varies && (times.size() == 1)) {
                    visible = shown;
                }
                continue;
            }
            for (std::size_t f = 0; f < visible.size(); ++f) {
                visible[f] = visible[f] && shown[varies ? f : 0];
            }
            if (std::find(visible.begin(), visible.end(), !visible.front()) == visible.end()) {
                visible.resize(1);
            }
            if (!varies && (visible.size() == 1) && visible.front()) {
                visible.clear();
            }
        }
    }

    // Leaves only those of kept, in any order, in ids.
    void
    keepIds(std::vector<std::int64_t>* kept,
            InstanceSelector::TimedIds* ids)
    {
        std::sort(kept->begin(), kept->end());
        kept->erase(std::unique(kept->begin(), kept->end()), kept->end());
        ids->all = *kept;
        PXR_NS::VtInt64Array previous;
        for (std::size_t f = 0; f < ids->perTime.size(); ++f) {
            const PXR_NS::VtInt64Array current = ids->perTime[f];
            if ((f > 0) && current.IsIdentical(previous)) {
                ids->perTime[f] = ids->perTime[f - 1];
                continue;
            }
            PXR_NS::VtInt64Array left;
            std::set_intersection(current.cbegin(), current.cend(), kept->begin(), kept->end(), std::back_inserter(left));
            ids->perTime[f] = left;
            previous = current;
        }
    }

    // Reads what the prims extracted from one instancer get besides their transforms: those from
    // firstPrim on, whose prototypes are those from firstPrototype on.
    bool
    finishPrototypes(const PXR_NS::UsdStageRefPtr& stage,
                     const PXR_NS::UsdPrim& instancer,
                     const Settings& settings,
                     const std::vector<PXR_NS::UsdTimeCode>& times,
                     const PXR_NS::UsdPrim& destination,
                     std::vector<CarriedPrimvar>* primvars,
                     std::size_t firstPrototype,
                     std::size_t firstPrim,
                     Extraction* extraction,
                     const std::function<bool()>& aborted)
    {
        std::vector<std::vector<ExtractedPrim*>> copies(extraction->prototypes.size() - firstPrototype);
        for (std::size_t i = firstPrim; i < extraction->prims.size(); ++i) {
            copies[extraction->prims[i].prototype - firstPrototype].push_back(&extraction->prims[i]);
        }
        const PXR_NS::TfToken purpose = PXR_NS::UsdGeomImageable(instancer).ComputePurpose();
        std::vector<MaterialBinding> materials;
        if (settings.bindMaterials) {
            materials = readMaterials(instancer, &extraction->readPaths);
        }
        const PXR_NS::UsdGeomPrimvarsAPI destinationPrimvars(destination);
        // Where the attributes of each primvar begin in Extraction::carried.
        std::vector<std::size_t> begins;
        for (CarriedPrimvar& one : *primvars) {
            if (!one.usable) {
                extraction->warnings.push_back(EffectInstance::tr("The primvar %1 of %2 is not carried to the extracted prims, since it does not have a "
                                                                  "value for each instance.")
                                                   .arg(QString::fromStdString(one.primvar.GetPrimvarName().GetString()), toQString(instancer.GetPath()))
                                                   .toStdString());
            }
            // The destination may be under the prim it comes from too.
            if (one.inherited && destination && (destinationPrimvars.FindPrimvarWithInheritance(one.primvar.GetPrimvarName()).GetAttr() == one.primvar.GetAttr())) {
                one.usable = false;
            }
            begins.push_back(extraction->carried.size());
            if (one.usable) {
                extraction->carried.insert(extraction->carried.end(), one.attributes.begin(), one.attributes.end());
            }
        }

        for (std::size_t p = firstPrototype; p < extraction->prototypes.size(); ++p) {
            if (aborted && aborted()) {
                return false;
            }
            Prototype& prototype = extraction->prototypes[p];
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(prototype.path);
            applyPrototypeVisibility(prim, times, copies[p - firstPrototype]);
            if ((purpose != PXR_NS::UsdGeomTokens->default_) && !prim.GetAttribute(PXR_NS::UsdGeomTokens->purpose).HasAuthoredValue()) {
                prototype.purpose = purpose;
            }
            const bool bindsItself = bindsMaterial(prim);
            for (const MaterialBinding& binding : materials) {
                if (!bindsItself || !binding.strength.IsEmpty()) {
                    prototype.materials.push_back(binding);
                }
            }
            const PXR_NS::UsdGeomPrimvarsAPI prototypePrimvars(prim);
            for (std::size_t i = 0; i < primvars->size(); ++i) {
                const CarriedPrimvar& one = (*primvars)[i];
                const PXR_NS::UsdGeomPrimvar own = prototypePrimvars.GetPrimvar(one.primvar.GetPrimvarName());
                if (!one.usable || (one.inherited && own && own.HasAuthoredValue())) {
                    continue;
                }
                for (std::size_t a = 0; a < one.attributes.size(); ++a) {
                    prototype.carried.push_back(begins[i] + a);
                }
                if ((one.attributes.size() == 1) && own && own.IsIndexed()) {
                    prototype.blockedIndices.push_back(own.GetIndicesAttr().GetName());
                }
            }
        }

        return true;
    }

    // Calls visit with every prim or property prim points at, until it returns true.
    bool
    anyTarget(const PXR_NS::UsdPrim& prim,
              const std::function<bool(const PXR_NS::SdfPath&)>& visit)
    {
        PXR_NS::SdfPathVector paths;
        for (const PXR_NS::UsdProperty& property : prim.GetAuthoredProperties()) {
            paths.clear();
            if (const PXR_NS::UsdRelationship relationship = property.As<PXR_NS::UsdRelationship>()) {
                relationship.GetTargets(&paths);
            } else if (const PXR_NS::UsdAttribute attribute = property.As<PXR_NS::UsdAttribute>()) {
                if (attribute.HasAuthoredConnections()) {
                    attribute.GetConnections(&paths);
                }
            }
            if (std::any_of(paths.begin(), paths.end(), visit)) {
                return true;
            }
        }

        return false;
    }

    // An instancer no instance of which is left.
    struct EmptiedInstancer {
        PXR_NS::SdfPath path;
        std::vector<PXR_NS::SdfPath> prototypes;
        // Something inside it that anything else needs. Empty for none.
        PXR_NS::SdfPath used;
    };

    // Deactivates the instancers that nothing left needs the inside of. References to the
    // prototypes compose without them, but what else points inside finds nothing there.
    bool
    readDeactivations(const PXR_NS::UsdStageRefPtr& stage,
                      const std::function<bool()>& aborted,
                      std::vector<EmptiedInstancer>* emptied,
                      Extraction* extraction)
    {
        if (emptied->empty()) {
            return true;
        }
        const auto isStrictlyInside = [](const PXR_NS::SdfPath& path, const PXR_NS::SdfPath& ancestor) {
            return (path != ancestor) && path.HasPrefix(ancestor);
        };
        std::unordered_map<PXR_NS::SdfPath, EmptiedInstancer*, PXR_NS::SdfPath::Hash> byPath;
        for (EmptiedInstancer& instancer : *emptied) {
            byPath[instancer.path] = &instancer;
            for (const PXR_NS::SdfPath& prototype : instancer.prototypes) {
                for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(stage->GetPrimAtPath(prototype), PXR_NS::UsdTraverseInstanceProxies())) {
                    if (instancer.used.IsEmpty()) {
                        anyTarget(prim, [&](const PXR_NS::SdfPath& target) {
                            if (!isStrictlyInside(target, instancer.path) || target.HasPrefix(prototype)) {
                                return false;
                            }
                            instancer.used = target.GetPrimPath();

                            return true;
                        });
                    }
                }
            }
            for (const Prototype& prototype : extraction->prototypes) {
                for (const MaterialBinding& binding : prototype.materials) {
                    if (isStrictlyInside(binding.material, instancer.path)) {
                        instancer.used = binding.material;
                    }
                }
            }
            for (const ExtractedPrim& prim : extraction->prims) {
                if (isStrictlyInside(prim.path, instancer.path)) {
                    instancer.used = prim.path;
                    break;
                }
            }
        }
        std::size_t count = 0;
        for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
            if ((++count % kPollInterval == 0) && aborted && aborted()) {
                return false;
            }
            anyTarget(prim, [&](const PXR_NS::SdfPath& target) {
                for (PXR_NS::SdfPath path = target.GetPrimPath().GetParentPath(); !path.IsEmpty() && !path.IsAbsoluteRootPath(); path = path.GetParentPath()) {
                    const auto found = byPath.find(path);
                    if ((found != byPath.end()) && !prim.GetPath().HasPrefix(path)) {
                        found->second->used = target.GetPrimPath();
                    }
                }

                return false;
            });
        }
        for (const EmptiedInstancer& instancer : *emptied) {
            if (instancer.used.IsEmpty()) {
                extraction->deactivated.push_back(instancer.path);
            } else {
                extraction->warnings.push_back(EffectInstance::tr("%1 has no instances left but stays active, since %2 inside it is still used.")
                                                   .arg(toQString(instancer.path), toQString(instancer.used))
                                                   .toStdString());
            }
        }

        return true;
    }

    U64
    digestOf(const Extraction& extraction)
    {
        ContentHasher hasher;
        hasher.appendU64(extraction.frames.size());
        for (double frame : extraction.frames) {
            hasher.appendDouble(frame);
        }
        hasher.appendBool(extraction.makesInstanceable);
        hasher.appendU64(extraction.xforms.size());
        for (const PXR_NS::SdfPath& path : extraction.xforms) {
            hasher.appendString(path.GetString());
        }
        hasher.appendU64(extraction.carried.size());
        for (const CarriedAttribute& attribute : extraction.carried) {
            hasher.appendString(attribute.name.GetString());
            hasher.appendString(attribute.typeName.GetAsToken().GetString());
            hasher.appendBool(attribute.isIndices);
            hasher.appendI64(attribute.elementSize);
            hasher.appendString(attribute.colorSpace.GetString());
            hasher.appendU64(attribute.perInstance);
            hasher.appendBool(attribute.scalar);
            hasher.appendU64(attribute.values.size());
            for (const PXR_NS::VtValue& value : attribute.values) {
                hasher.appendU64((U64)value.GetHash());
            }
        }
        hasher.appendU64(extraction.prototypes.size());
        for (const Prototype& prototype : extraction.prototypes) {
            hasher.appendString(prototype.path.GetString());
            hasher.appendBool(prototype.needsXformType);
            hasher.appendBool(prototype.instanceable);
            hasher.appendString(prototype.purpose.GetString());
            hasher.appendU64(prototype.materials.size());
            for (const MaterialBinding& binding : prototype.materials) {
                hasher.appendString(binding.relationship.GetString());
                hasher.appendString(binding.material.GetString());
                hasher.appendString(binding.strength.GetString());
            }
            hasher.appendU64(prototype.carried.size());
            for (std::size_t carried : prototype.carried) {
                hasher.appendU64(carried);
            }
            hasher.appendU64(prototype.blockedIndices.size());
            for (const PXR_NS::TfToken& name : prototype.blockedIndices) {
                hasher.appendString(name.GetString());
            }
        }
        hasher.appendU64(extraction.prims.size());
        for (const ExtractedPrim& prim : extraction.prims) {
            hasher.appendString(prim.path.GetString());
            hasher.appendU64(prim.prototype);
            hasher.appendBytes(prim.transform.data(), 16 * sizeof(double));
            hasher.appendU64(prim.transforms.size());
            for (const PXR_NS::GfMatrix4d& transform : prim.transforms) {
                hasher.appendBytes(transform.data(), 16 * sizeof(double));
            }
            hasher.appendBool(prim.resetsXformStack);
            hasher.appendU64(prim.visible.size());
            for (bool visible : prim.visible) {
                hasher.appendBool(visible);
            }
            hasher.appendI64(prim.element);
            hasher.appendU64(prim.elements.size());
            hasher.appendBytes(prim.elements.data(), prim.elements.size() * sizeof(std::int64_t));
        }
        hasher.appendU64(extraction.removals.size());
        for (const InstanceAuthoring::Removal& removal : extraction.removals) {
            hasher.appendU64(removal.digest);
        }
        hasher.appendU64(extraction.deactivated.size());
        for (const PXR_NS::SdfPath& path : extraction.deactivated) {
            hasher.appendString(path.GetString());
        }

        return hasher.finalize();
    }

    // Whether anything of extraction is one value for each frame.
    bool
    isSampled(const Extraction& extraction)
    {
        return std::any_of(extraction.prims.begin(), extraction.prims.end(), [](const ExtractedPrim& prim) {
                   return !prim.transforms.empty() || !prim.elements.empty() || (prim.visible.size() > 1);
               })
            || std::any_of(extraction.carried.begin(), extraction.carried.end(), [](const CarriedAttribute& attribute) { return attribute.values.size() > 1; }) || std::any_of(extraction.removals.begin(), extraction.removals.end(), [](const InstanceAuthoring::Removal& removal) { return !removal.frames.empty(); });
    }

    // Authors on prim what one value per frame in values comes down to: a default when all are
    // equal, else time samples that leave out the inside of each run of equal values. A held
    // attribute needs only the first of each run.
    template <typename T>
    bool
    authorValues(const PXR_NS::SdfAttributeSpecHandle& attribute,
                 const std::vector<double>& times,
                 std::size_t count,
                 bool held,
                 const T& valueAt)
    {
        if (!attribute) {
            return false;
        }
        PXR_NS::SdfTimeSampleMap samples;
        PXR_NS::VtValue previous = valueAt(0);
        for (std::size_t f = 1; f < count; ++f) {
            PXR_NS::VtValue value = valueAt(f);
            if (value == previous) {
                continue;
            }
            if (samples.empty()) {
                samples[times[0]] = previous;
            }
            if (!held) {
                samples[times[f - 1]] = previous;
            }
            samples[times[f]] = value;
            previous = value;
        }
        if (samples.empty()) {
            return attribute->SetDefaultValue(previous);
        }
        attribute->SetField(PXR_NS::SdfFieldKeys->TimeSamples, PXR_NS::VtValue::Take(samples));

        return true;
    }

    bool
    authorCarried(const PXR_NS::SdfPrimSpecHandle& prim,
                  const CarriedAttribute& carried,
                  const ExtractedPrim& extracted,
                  const std::vector<double>& times)
    {
        const PXR_NS::SdfAttributeSpecHandle attribute = PXR_NS::SdfAttributeSpec::New(prim, carried.name.GetString(), carried.typeName);
        if (!attribute) {
            return false;
        }
        if (!carried.isIndices) {
            attribute->SetInfo(PXR_NS::UsdGeomTokens->interpolation, PXR_NS::VtValue(PXR_NS::UsdGeomTokens->constant));
            if (carried.elementSize > 0) {
                attribute->SetInfo(PXR_NS::UsdGeomTokens->elementSize, PXR_NS::VtValue(carried.elementSize));
            }
            if (!carried.colorSpace.IsEmpty()) {
                attribute->SetColorSpace(carried.colorSpace);
            }
        }
        if (carried.perInstance == 0) {
            return authorValues(attribute, times, carried.values.size(), false, [&carried](std::size_t f) { return carried.values[f]; });
        }
        const std::size_t count = std::max(carried.values.size(), extracted.elements.empty() ? std::size_t(1) : extracted.elements.size());
        std::size_t begin = 0;
        while ((begin < extracted.elements.size()) && (extracted.elements[begin] < 0)) {
            ++begin;
        }
        std::size_t last = begin;

        return authorValues(attribute, times, count, false, [&](std::size_t f) {
            if (extracted.elements.empty()) {
                return readElement(carried, f, extracted.element);
            }
            if (extracted.elements[f] >= 0) {
                last = f;
            }

            return readElement(carried, last, extracted.elements[last]);
        });
    }
} // anonymous namespace

bool
readPointInstances(const PXR_NS::UsdStageRefPtr& stage,
                   const std::vector<InstanceSelector::Entry>& entries,
                   const Settings& settings,
                   const std::vector<double>& frames,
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
    if (frames.empty()) {
        return fail(EffectInstance::tr("No frame to read."), errorMessage);
    }

    std::vector<PXR_NS::UsdTimeCode> times;
    for (double frame : frames) {
        times.push_back(PXR_NS::UsdTimeCode(frameToTime(frame)));
    }
    const bool hides = settings.removal == InstanceAuthoring::eRemovalHide;
    std::vector<InstanceSelector::Selection> selections;
    std::vector<InstanceSelector::TimedIds> selectedIds;
    std::vector<bool> selectsAll;
    std::vector<PXR_NS::SdfPath> instancers;
    extraction->readPaths.push_back(settings.primPath.GetString());
    for (const InstanceSelector::Entry& entry : entries) {
        extraction->readPaths.push_back(entry.path);
        InstanceSelector::Selection selection;
        InstanceSelector::TimedIds ids;
        if (!InstanceSelector::resolveOverTime(stage, entry, InstanceSelector::eInstanceSetSelected, times, hides, aborted, &selection, &ids, errorMessage)) {
            return false;
        }
        extraction->warnings.insert(extraction->warnings.end(), selection.warnings.begin(), selection.warnings.end());
        if (ids.all.empty()) {
            continue;
        }
        instancers.push_back(selection.path);
        selections.push_back(std::move(selection));
        selectedIds.push_back(std::move(ids));
        selectsAll.push_back(entry.all);
    }
    if (selections.empty()) {
        return true;
    }
    if (!checkNotPrototypes(stage, instancers, aborted, errorMessage)) {
        return false;
    }

    extraction->makesInstanceable = settings.makeInstanceable;
    PathSet defined;
    // The instance each path was given to, when instancers can compete for one.
    std::unordered_map<PXR_NS::SdfPath, std::pair<std::size_t, std::int64_t>, PXR_NS::SdfPath::Hash> owners;
    std::vector<EmptiedInstancer> emptied;
    for (std::size_t s = 0; s < selections.size(); ++s) {
        const InstanceSelector::Selection& selection = selections[s];
        const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(selection.path));
        std::vector<bool> shown;
        for (const PXR_NS::UsdTimeCode& time : times) {
            shown.push_back(instancer.ComputeVisibility(time) != PXR_NS::UsdGeomTokens->invisible);
        }
        if (std::find(shown.begin(), shown.end(), true) == shown.end()) {
            extraction->warnings.push_back(EffectInstance::tr("%1 is hidden, so none of its instances is extracted.").arg(toQString(selection.path)).toStdString());
            continue;
        }

        const auto varies = [](const PXR_NS::UsdAttribute& attribute) { return attribute && attribute.ValueMightBeTimeVarying(); };
        const bool indicesVary = varies(instancer.GetProtoIndicesAttr()) || varies(instancer.GetIdsAttr());
        // Velocities move the instances away from even a single sample of their positions.
        const bool placesVary = indicesVary || varies(instancer.GetPositionsAttr()) || varies(instancer.GetOrientationsAttr())
            || varies(instancer.GetOrientationsfAttr()) || varies(instancer.GetScalesAttr()) || instancer.GetVelocitiesAttr().HasAuthoredValue()
            || instancer.GetAccelerationsAttr().HasAuthoredValue() || instancer.GetAngularVelocitiesAttr().HasAuthoredValue();
        const bool maskVaries = varies(instancer.GetInvisibleIdsAttr());
        PXR_NS::UsdGeomXformCache xformCache(times.front());
        const bool instancerMoves = worldTransformVaries(instancer.GetPrim(), &xformCache);
        std::vector<CarriedPrimvar> primvars = readPrimvars(instancer.GetPrim(), times, settings.scalarPrimvars);
        const bool hasElements = std::any_of(primvars.begin(), primvars.end(), [](const CarriedPrimvar& one) { return one.attributes.front().perInstance > 0; });
        const bool elementsVary = hasElements
            && std::any_of(primvars.begin(), primvars.end(), [](const CarriedPrimvar& one) { return one.attributes.front().values.size() > 1; });

        PXR_NS::VtIntArray protoIndices;
        PXR_NS::VtInt64Array ids;
        // Without the prototypes' own transforms, since asking for them fails as a whole when a
        // single instance has a wrong prototype number.
        PXR_NS::VtArray<PXR_NS::GfMatrix4d> transforms;
        std::vector<std::int64_t> maskedIds;
        PXR_NS::GfMatrix4d instancerToWorld;
        InstanceTracker tracker(selection, selectsAll[s]);
        PrototypeReader prototypes(stage, instancer, times.front(), extraction);
        Destination destination;
        const std::size_t firstPrototype = extraction->prototypes.size();
        const std::size_t firstPrim = extraction->prims.size();
        std::size_t checkedPrototypes = firstPrototype;
        std::size_t count = 0;
        for (std::size_t f = 0; f < times.size(); ++f) {
            if (aborted && aborted()) {
                return false;
            }
            const bool isFirst = f == 0;
            if (isFirst || indicesVary) {
                protoIndices.clear();
                instancer.GetProtoIndicesAttr().Get(&protoIndices, times[f]);
                ids.clear();
                instancer.GetIdsAttr().Get(&ids, times[f]);
                if (!ids.empty() && (ids.size() != protoIndices.size())) {
                    return fail(EffectInstance::tr("%1 has %2 instances but %3 ids at frame %4, so its instances cannot be told apart. Give it "
                                                   "one id per instance.")
                                    .arg(toQString(selection.path), QString::number(protoIndices.size()), QString::number(ids.size()),
                                         QString::number(frames[f])),
                                errorMessage);
                }
                tracker.update(ids, (std::int64_t)protoIndices.size());
            }
            if (isFirst || placesVary) {
                if (!instancer.ComputeInstanceTransformsAtTime(&transforms, times[f], times[f], PXR_NS::UsdGeomPointInstancer::ExcludeProtoXform,
                                                               PXR_NS::UsdGeomPointInstancer::IgnoreMask)
                    || (transforms.size() != protoIndices.size())) {
                    return fail(isFirst ? EffectInstance::tr("The instances of %1 have no usable transforms. Give it one position per instance.").arg(toQString(selection.path))
                                        : EffectInstance::tr("The instances of %1 have no usable transforms at frame %2. Give it one position per instance.")
                                              .arg(toQString(selection.path), QString::number(frames[f])),
                                errorMessage);
                }
            }
            if (isFirst || maskVaries) {
                maskedIds = readMaskedIds(instancer, times[f]);
            }
            if (isFirst || instancerMoves) {
                xformCache.SetTime(times[f]);
                instancerToWorld = xformCache.GetLocalToWorldTransform(instancer.GetPrim());
            }
            prototypes.setTime(times[f]);
            checkElements(f, (std::int64_t)protoIndices.size(), &primvars);

            const bool moves = placesVary || instancerMoves || prototypes.isVarying() || (destination.worldToParent.size() > 1);
            for (TrackedInstance& instance : tracker.instances) {
                if ((++count % kPollInterval == 0) && aborted && aborted()) {
                    return false;
                }
                const bool exists = instance.index >= 0;
                if (exists) {
                    const int number = protoIndices.cdata()[instance.index];
                    if (!instance.existed) {
                        instance.existed = true;
                        instance.prototypeNumber = number;
                    }
                    instance.changesPrototype = instance.changesPrototype || (instance.prototypeNumber != number);
                }
                const bool drawn = exists && shown[f] && !std::binary_search(maskedIds.begin(), maskedIds.end(), instance.id);
                const bool starts = drawn && !instance.drawn;
                if (starts) {
                    instance.drawn = true;
                    const PrototypeReader::Entry* prototype = prototypes.get(instance.prototypeNumber);
                    if (!prototype || (prototype->status != PrototypeReader::eStatusFound)) {
                        continue;
                    }
                    if (destination.parent.IsEmpty()) {
                        const PXR_NS::SdfPath parent = settings.flatten ? settings.primPath : settings.primPath.AppendChild(selection.path.GetNameToken());
                        if (!readDestination(stage, parent, times, &defined, &extraction->xforms, &destination, errorMessage)) {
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
                    prim.path = destination.parent.AppendChild(PXR_NS::TfToken(prefix + std::to_string(instance.number)));
                    prim.prototype = prototype->index;
                    prim.resetsXformStack = destination.singular;
                    prim.element = instance.index;
                    if (destination.parentExists && stage->GetPrimAtPath(prim.path)) {
                        return fail(EffectInstance::tr("The input already has a prim at %1, where %2[%3] would be extracted. Change Primitive Path or "
                                                       "Primitive Name.")
                                        .arg(toQString(prim.path), toQString(selection.path), QString::number(instance.number)),
                                    errorMessage);
                    }
                    if (selections.size() > 1) {
                        const auto owner = owners.emplace(prim.path, std::make_pair(s, instance.number));
                        if (!owner.second) {
                            return fail(EffectInstance::tr("%1[%2] and %3[%4] would both be extracted to %5. Extract them with separate nodes that "
                                                           "differ in Primitive Path or Primitive Name%6.")
                                            .arg(toQString(selections[owner.first->second.first].path), QString::number(owner.first->second.second),
                                                 toQString(selection.path), QString::number(instance.number), toQString(prim.path),
                                                 settings.flatten ? EffectInstance::tr(", or turn Flatten Hierarchy off") : QString()),
                                        errorMessage);
                        }
                    }
                    if (!isFirst) {
                        if (hasElements) {
                            prim.elements.assign(times.size(), -1);
                        }
                        prim.visible.assign(times.size(), true);
                        std::fill(prim.visible.begin(), prim.visible.begin() + (std::ptrdiff_t)f, false);
                    }
                    instance.prim = extraction->prims.size();
                    instance.extracted = true;
                    extraction->prims.push_back(prim);
                }
                if (!instance.extracted) {
                    continue;
                }

                ExtractedPrim& prim = extraction->prims[instance.prim];
                if (!drawn && prim.visible.empty()) {
                    prim.visible.assign(times.size(), true);
                }
                if (!prim.visible.empty()) {
                    prim.visible[f] = drawn;
                }
                if (hasElements) {
                    const std::int64_t element = exists ? instance.index : -1;
                    if ((element != prim.element) && prim.elements.empty()) {
                        prim.elements.assign(times.size(), prim.element);
                    }
                    if (!prim.elements.empty()) {
                        prim.elements[f] = element;
                    }
                }
                if (starts || moves) {
                    PXR_NS::GfMatrix4d transform = !prim.transforms.empty() ? prim.transforms[f - 1] : prim.transform;
                    if (exists) {
                        transform = prototypes.get(instance.prototypeNumber)->transform * transforms.cdata()[instance.index] * instancerToWorld;
                        if (!destination.singular) {
                            transform *= destination.worldToParent[(destination.worldToParent.size() > 1) ? f : 0];
                        }
                    }
                    if (starts) {
                        prim.transform = transform;
                    } else if (!prim.transforms.empty() || (transform != prim.transform)) {
                        if (prim.transforms.empty()) {
                            prim.transforms.reserve(times.size());
                            prim.transforms.assign(f, prim.transform);
                        }
                        prim.transforms.push_back(transform);
                    }
                }
            }
            if (!indicesVary && !maskVaries && !elementsVary && !placesVary && !instancerMoves && !prototypes.isVarying()
                && (destination.worldToParent.size() <= 1) && (std::find(shown.begin(), shown.end(), !shown.front()) == shown.end())) {
                break;
            }
        }

        IndexList masked;
        IndexList unnumbered;
        IndexList missing;
        IndexList inactive;
        IndexList switching;
        std::vector<std::int64_t> extractedIds;
        const auto addTo = [](IndexList* list, const TrackedInstance& instance) {
            if (instance.later) {
                ++list->later;
            } else {
                list->add(instance.number);
            }
        };
        for (const TrackedInstance& instance : tracker.instances) {
            if (instance.extracted) {
                extractedIds.push_back(instance.id);
                if (instance.changesPrototype) {
                    addTo(&switching, instance);
                }
                continue;
            }
            const PrototypeReader::Entry* prototype = instance.drawn ? prototypes.get(instance.prototypeNumber) : nullptr;
            addTo(!instance.drawn                                               ? &masked
                      : !prototype                                              ? &unnumbered
                      : (prototype->status == PrototypeReader::eStatusInactive) ? &inactive
                                                                                : &missing,
                  instance);
        }
        const std::pair<const IndexList*, QString> notes[] = {
            { &masked, EffectInstance::tr("Already hidden or inactive, so not extracted: %1.") },
            { &unnumbered, EffectInstance::tr("Not extracted, their prototype number being out of range: %1.") },
            { &missing, EffectInstance::tr("Not extracted, no loaded prim being at their prototype's path: %1.") },
            { &inactive, EffectInstance::tr("Not extracted, their prototype being inactive: %1.") },
            { &switching, EffectInstance::tr("Drawn with another prototype at some frames, but extracted with the one they have first: %1.") },
        };
        for (const std::pair<const IndexList*, QString>& note : notes) {
            if (!note.first->isEmpty()) {
                extraction->warnings.push_back(note.second.arg(note.first->describe(selection.path)).toStdString());
            }
        }
        if (extractedIds.empty()) {
            continue;
        }

        if (!finishPrototypes(stage, instancer.GetPrim(), settings, times, destination.deepest, &primvars, firstPrototype, firstPrim, extraction, aborted)) {
            return false;
        }
        const bool leavesNone = (extractedIds.size() == tracker.instances.size()) && !tracker.leavesSome();
        if (settings.deactivateExtracted && leavesNone) {
            EmptiedInstancer one;
            one.path = selection.path;
            for (std::size_t p = firstPrototype; p < extraction->prototypes.size(); ++p) {
                one.prototypes.push_back(extraction->prototypes[p].path);
            }
            emptied.push_back(one);
        }
        if (extractedIds.size() != tracker.instances.size()) {
            keepIds(&extractedIds, &selectedIds[s]);
        }
        InstanceAuthoring::Removal removal;
        if (!InstanceAuthoring::readRemovalOverTime(stage, selection.path, settings.removal, selectedIds[s], frames, frameToTime, aborted, &removal, errorMessage)) {
            return false;
        }
        extraction->removals.push_back(removal);
    }
    if (!readDeactivations(stage, aborted, &emptied, extraction)) {
        return false;
    }
    if (isSampled(*extraction)) {
        extraction->frames = frames;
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
    std::vector<double> times;
    for (double frame : extraction.frames) {
        times.push_back(SceneNodeAuthoring::frameToTimeCode(edit, frame).GetValue());
    }
    const PXR_NS::TfToken xformType("Xform");
    const PXR_NS::TfToken opName("xformOp:transform");
    const PXR_NS::VtValue order(PXR_NS::VtTokenArray { opName });
    const PXR_NS::VtValue resettingOrder(PXR_NS::VtTokenArray { PXR_NS::UsdGeomXformOpTypes->resetXformStack, opName });
    PXR_NS::SdfTokenListOp bindingApi;
    bindingApi.SetPrependedItems({ PXR_NS::TfToken("MaterialBindingAPI") });
    const auto toVisibility = [](bool visible) {
        return PXR_NS::VtValue(visible ? PXR_NS::UsdGeomTokens->inherited : PXR_NS::UsdGeomTokens->invisible);
    };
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
        if (!opOrder
            || !authorValues(transform, times, std::max<std::size_t>(1, extracted.transforms.size()), false,
                             [&extracted](std::size_t f) { return PXR_NS::VtValue(extracted.transforms.empty() ? extracted.transform : extracted.transforms[f]); })
            || !opOrder->SetDefaultValue(extracted.resetsXformStack ? resettingOrder : order)) {
            return failAt(extracted.path);
        }
        prim->SetInfo(PXR_NS::SdfFieldKeys->References, references[extracted.prototype]);
        if (extraction.makesInstanceable || prototype.instanceable) {
            prim->SetInstanceable(extraction.makesInstanceable);
        }
        bool authored = extracted.visible.empty()
            || authorValues(PXR_NS::SdfAttributeSpec::New(prim, PXR_NS::UsdGeomTokens->visibility.GetString(), PXR_NS::SdfValueTypeNames->Token), times,
                            extracted.visible.size(), true, [&](std::size_t f) { return toVisibility(extracted.visible[f]); });
        if (!prototype.purpose.IsEmpty()) {
            const PXR_NS::SdfAttributeSpecHandle purpose = PXR_NS::SdfAttributeSpec::New(prim, PXR_NS::UsdGeomTokens->purpose.GetString(), PXR_NS::SdfValueTypeNames->Token, PXR_NS::SdfVariabilityUniform);
            authored = authored && purpose && purpose->SetDefaultValue(PXR_NS::VtValue(prototype.purpose));
        }
        for (std::size_t carried : prototype.carried) {
            authored = authored && authorCarried(prim, extraction.carried[carried], extracted, times);
        }
        for (const PXR_NS::TfToken& name : prototype.blockedIndices) {
            const PXR_NS::SdfAttributeSpecHandle indices = PXR_NS::SdfAttributeSpec::New(prim, name.GetString(), PXR_NS::SdfValueTypeNames->IntArray);
            authored = authored && indices && indices->SetDefaultValue(PXR_NS::VtValue(PXR_NS::SdfValueBlock()));
        }
        if (!prototype.materials.empty()) {
            prim->SetInfo(PXR_NS::UsdTokens->apiSchemas, PXR_NS::VtValue(bindingApi));
        }
        for (const MaterialBinding& binding : prototype.materials) {
            const PXR_NS::SdfRelationshipSpecHandle relationship = PXR_NS::SdfRelationshipSpec::New(prim, binding.relationship.GetString(), false);
            if (!relationship) {
                authored = false;
                break;
            }
            relationship->GetTargetPathList().GetExplicitItems().push_back(binding.material);
            if (!binding.strength.IsEmpty()) {
                relationship->SetInfo(PXR_NS::UsdShadeTokens->bindMaterialAs, PXR_NS::VtValue(binding.strength));
            }
        }
        if (!authored) {
            return failAt(extracted.path);
        }
    }
    for (const PXR_NS::SdfPath& path : extraction.deactivated) {
        const PXR_NS::SdfPrimSpecHandle prim = PXR_NS::SdfCreatePrimInLayer(edit.layer, path);
        if (!prim) {
            return failAt(path);
        }
        prim->SetActive(false);
    }
    if (!mark.IsClean()) {
        return failAt(extraction.prims.empty() ? edit.layer->GetPseudoRoot()->GetPath() : extraction.prims.front().path);
    }

    return InstanceAuthoring::authorRemovals(edit, extraction.removals, errorMessage);
} // authorExtraction
} // namespace InstanceExtraction

NATRON_NAMESPACE_EXIT
