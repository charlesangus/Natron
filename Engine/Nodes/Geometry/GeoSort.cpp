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

#include "GeoSort.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <numeric>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {
using GeoAttribOps::Vec3;

std::uint64_t
mix(std::uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;

    return x ^ (x >> 31);
}

// The old offsets of one class in their new order.
typedef std::vector<std::size_t> Order;

bool
isIdentity(const Order& order,
           const std::vector<std::size_t>& live)
{
    return order == live;
}

void
applyShift(Order& order,
           int offset)
{
    if (order.empty()) {
        return;
    }
    const std::int64_t n = (std::int64_t)order.size();
    std::int64_t shift = offset % n;
    if (shift < 0) {
        shift += n;
    }
    std::rotate(order.begin(), order.begin() + shift, order.end());
}

void
sortByKeys(Order& order,
           const std::vector<double>& keysByOffset)
{
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const double ka = keysByOffset[a];
        const double kb = keysByOffset[b];
        // NaN keys form one equivalence class after every number, which keeps the comparison a strict weak ordering.
        return !std::isnan(ka) && (std::isnan(kb) || ka < kb);
    });
}

bool
attributeKeys(const GeoDetail& detail,
              GeoAttribClassEnum cls,
              const std::string& name,
              int component,
              std::vector<double>& keys,
              std::string* error)
{
    const GeoAttribute* attribute = detail.findAttribute(cls, name);
    if (!attribute) {
        *error = "The attribute \"" + name + "\" does not exist.";

        return false;
    }
    if (!GeoAttribOps::requireNumeric(*attribute, error)) {
        return false;
    }
    if (component < 0 || component >= attribute->tupleSize()) {
        *error = "The attribute \"" + name + "\" has no component " + std::to_string(component) + ".";

        return false;
    }
    std::vector<double> values;
    GeoAttribOps::readAll(*attribute, values);
    const std::size_t tupleSize = (std::size_t)attribute->tupleSize();
    keys.assign(attribute->size(), 0.);
    for (std::size_t o = 0; o < keys.size(); ++o) {
        keys[o] = values[o * tupleSize + (std::size_t)component];
    }

    return true;
}

// One position per offset of the class: a point's own, a primitive's mean over its points.
std::vector<Vec3>
classPositions(const GeoDetail& detail,
               GeoAttribClassEnum cls)
{
    const std::vector<std::array<double, 3>> points = geoPointPositions(detail);
    if (cls == eGeoAttribClassPoint) {
        std::vector<Vec3> out(points.size());
        std::copy(points.begin(), points.end(), out.begin());

        return out;
    }
    std::vector<Vec3> out(detail.elementOffsetSize(eGeoAttribClassPrimitive), Vec3 { 0., 0., 0. });
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoVertexRange range = detail.primitiveVertices(prim);
        Vec3 sum = { 0., 0., 0. };
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            const auto& p = points[(std::size_t)detail.vertexPoint(v)];
            for (std::size_t c = 0; c < 3; ++c) {
                sum[c] += p[c];
            }
        }
        for (std::size_t c = 0; c < 3; ++c) {
            out[(std::size_t)prim][c] = range.count > 0 ? sum[c] / (double)range.count : 0.;
        }
    });

    return out;
}

bool
orderClass(const GeoDetail& detail,
           GeoAttribClassEnum cls,
           GeoSortModeEnum mode,
           const std::string& attribute,
           int component,
           int offset,
           bool reverse,
           const GeoSortParams& params,
           Order& order,
           std::string* error)
{
    const std::vector<std::size_t> live = geoLiveOffsets(detail.indexMap(cls));
    order = live;
    const std::size_t offsetSize = detail.elementOffsetSize(cls);
    switch (mode) {
    case eGeoSortNoChange:
        break;
    case eGeoSortByVertexOrder: {
        std::vector<double> keys(offsetSize, 0.);
        if (cls == eGeoAttribClassPoint) {
            std::vector<char> seen(offsetSize, 0);
            Order first;
            detail.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
                const std::size_t p = (std::size_t)detail.vertexPoint(v);
                if (!seen[p]) {
                    seen[p] = 1;
                    first.push_back(p);
                }
            });
            for (const std::size_t p : live) {
                if (!seen[p]) {
                    first.push_back(p);
                }
            }
            order = first;
        } else {
            for (const std::size_t prim : live) {
                const GeoVertexRange range = detail.primitiveVertices((GeoOffset)prim);
                GeoOffset lowest = detail.pointMap().offsetSize();
                for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
                    lowest = std::min(lowest, detail.vertexPoint(v));
                }
                keys[prim] = (double)lowest;
            }
            sortByKeys(order, keys);
        }
        break;
    }
    case eGeoSortRandom: {
        std::vector<double> keys(offsetSize, 0.);
        for (std::size_t i = 0; i < live.size(); ++i) {
            keys[live[i]] = (double)(mix(mix((std::uint64_t)(std::int64_t)params.seed) ^ (std::uint64_t)i) >> 11);
        }
        sortByKeys(order, keys);
        break;
    }
    case eGeoSortAlongVector:
    case eGeoSortNearPoint: {
        const std::vector<Vec3> positions = classPositions(detail, cls);
        std::vector<double> keys(offsetSize, 0.);
        for (const std::size_t o : live) {
            if (mode == eGeoSortAlongVector) {
                keys[o] = positions[o][0] * params.vector[0] + positions[o][1] * params.vector[1] + positions[o][2] * params.vector[2];
            } else {
                const double dx = positions[o][0] - params.point[0];
                const double dy = positions[o][1] - params.point[1];
                const double dz = positions[o][2] - params.point[2];
                keys[o] = dx * dx + dy * dy + dz * dz;
            }
        }
        sortByKeys(order, keys);
        break;
    }
    case eGeoSortByAttribute: {
        std::vector<double> keys;
        if (!attributeKeys(detail, cls, attribute, component, keys, error)) {
            return false;
        }
        sortByKeys(order, keys);
        break;
    }
    case eGeoSortReverse:
        std::reverse(order.begin(), order.end());
        break;
    case eGeoSortShift:
        applyShift(order, offset);
        break;
    }
    if (reverse) {
        std::reverse(order.begin(), order.end());
    }

    return true;
}

std::vector<std::size_t>
sequence(std::size_t count)
{
    std::vector<std::size_t> out(count);
    std::iota(out.begin(), out.end(), std::size_t(0));

    return out;
}

GeoDetail
rebuild(const GeoDetail& in,
        const Order& pointOrder,
        const Order& primitiveOrder)
{
    GeoDetailBuilder out;
    out.setPointPrecision64(in.pointPrecision64());
    const GeoAttribClassEnum classes[] = { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive, eGeoAttribClassDetail };
    for (const GeoAttribClassEnum cls : classes) {
        for (std::size_t i = 0; i < in.attributeCount(cls); ++i) {
            const GeoAttribute& source = in.attribute(cls, i);
            if (cls == eGeoAttribClassPoint && source.name() == GeoDetail::kPositionName) {
                continue;
            }
            GeoAttribute& added = out.addAttribute(cls, source.desc());
            geoAdoptDefault(source, added);
        }
    }
    for (const GeoDetailConstPtr& shared : in.sharedDetails()) {
        out.addSharedDetail(shared);
    }

    std::vector<GeoOffset> pointRemap((std::size_t)in.pointMap().offsetSize(), -1);
    for (std::size_t i = 0; i < pointOrder.size(); ++i) {
        pointRemap[pointOrder[i]] = (GeoOffset)i;
    }
    if (!pointOrder.empty()) {
        out.appendPoints((GeoIndex)pointOrder.size());
    }

    std::vector<GeoOffset> primitiveRemap((std::size_t)in.primitiveMap().offsetSize(), -1);
    std::vector<GeoOffset> vertexRemap((std::size_t)in.vertexMap().offsetSize(), -1);
    Order vertexOrder;
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (std::size_t i = 0; i < primitiveOrder.size();) {
        const GeoPrimitiveTypeEnum type = in.primitiveType((GeoOffset)primitiveOrder[i]);
        counts.clear();
        corners.clear();
        const std::size_t runBegin = i;
        for (; i < primitiveOrder.size() && in.primitiveType((GeoOffset)primitiveOrder[i]) == type; ++i) {
            const GeoVertexRange range = in.primitiveVertices((GeoOffset)primitiveOrder[i]);
            counts.push_back((std::int32_t)range.count);
            for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
                vertexRemap[(std::size_t)v] = (GeoOffset)vertexOrder.size();
                vertexOrder.push_back((std::size_t)v);
                corners.push_back(pointRemap[(std::size_t)in.vertexPoint(v)]);
            }
        }
        const GeoOffset first = out.appendPrimitives(type, counts, corners);
        for (std::size_t k = runBegin; k < i; ++k) {
            primitiveRemap[primitiveOrder[k]] = first + (GeoOffset)(k - runBegin);
        }
    }

    const std::pair<GeoAttribClassEnum, const Order*> moved[] = {
        { eGeoAttribClassPoint, &pointOrder },
        { eGeoAttribClassVertex, &vertexOrder },
        { eGeoAttribClassPrimitive, &primitiveOrder },
    };
    for (const auto& [cls, order] : moved) {
        if (order->empty()) {
            continue;
        }
        const std::vector<std::size_t> destination = sequence(order->size());
        for (std::size_t i = 0; i < in.attributeCount(cls); ++i) {
            const GeoAttribute& source = in.attribute(cls, i);
            if (GeoAttribute* target = out.attributeForWriting(cls, source.name())) {
                geoCopyAttributeElements(source, *order, *target, destination);
            }
        }
    }
    for (std::size_t i = 0; i < in.attributeCount(eGeoAttribClassDetail); ++i) {
        const GeoAttribute& source = in.attribute(eGeoAttribClassDetail, i);
        const std::size_t zero = 0;
        if (GeoAttribute* target = out.attributeForWriting(eGeoAttribClassDetail, source.name())) {
            geoCopyAttributeElements(source, std::span<const std::size_t>(&zero, 1), *target, std::span<const std::size_t>(&zero, 1));
        }
    }

    const std::pair<GeoAttribClassEnum, const std::vector<GeoOffset>*> groupClasses[] = {
        { eGeoAttribClassPoint, &pointRemap },
        { eGeoAttribClassVertex, &vertexRemap },
        { eGeoAttribClassPrimitive, &primitiveRemap },
    };
    for (const auto& [cls, remap] : groupClasses) {
        for (const std::string& name : in.groupNames(cls)) {
            const GeoElementGroup* source = in.findGroup(cls, name);
            if (!source) {
                continue;
            }
            std::vector<GeoOffset> members;
            source->forEachLiveMember(in.indexMap(cls), [&](GeoIndex /*index*/, GeoOffset offset) {
                members.push_back((*remap)[(std::size_t)offset]);
            });
            out.addGroup(cls, name).add(members);
        }
    }
    for (const std::string& name : in.edgeGroupNames()) {
        if (const GeoEdgeGroup* source = in.findEdgeGroup(name)) {
            out.addEdgeGroup(name).add(source->remappedPoints(pointRemap).edges());
        }
    }

    return out.finish();
}
} // anonymous namespace

bool
geoSort(const GeoDetail& in,
        const GeoSortParams& params,
        GeoDetail* out,
        std::string* errorMessage)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };
    try {
        std::string error;
        Order pointOrder;
        Order primitiveOrder;
        if (!orderClass(in, eGeoAttribClassPoint, params.pointSort, params.pointAttribute, params.pointComponent, params.pointOffset, params.reversePoints, params, pointOrder, &error)
            || !orderClass(in, eGeoAttribClassPrimitive, params.primitiveSort, params.primitiveAttribute, params.primitiveComponent, params.primitiveOffset, params.reversePrimitives, params, primitiveOrder, &error)) {
            return fail(error);
        }
        const bool unchanged = isIdentity(pointOrder, geoLiveOffsets(in.pointMap())) && isIdentity(primitiveOrder, geoLiveOffsets(in.primitiveMap()));
        if (unchanged) {
            *out = in;

            return true;
        }
        *out = rebuild(in, pointOrder, primitiveOrder);
    } catch (const std::exception& e) {
        return fail(e.what());
    }

    return true;
}

GeoSort::GeoSort(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoSort::~GeoSort()
{
}

const NodeSpec*
GeoSort::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

namespace {
std::vector<ChoiceOption>
sortModes()
{
    std::vector<ChoiceOption> modes;
    modes.push_back(ChoiceOption("noChange", QObject::tr("No Change").toStdString(), QObject::tr("Keep the order.").toStdString()));
    modes.push_back(ChoiceOption("byVertexOrder", QObject::tr("By Vertex Order").toStdString(),
                                 QObject::tr("Points in the order the primitives' vertices first use them; primitives by their lowest point number.").toStdString()));
    modes.push_back(ChoiceOption("random", QObject::tr("Random").toStdString(), QObject::tr("A shuffle that depends only on the Seed.").toStdString()));
    modes.push_back(ChoiceOption("alongVector", QObject::tr("Along Vector").toStdString(), QObject::tr("By how far along the Vector the position is, lowest first.").toStdString()));
    modes.push_back(ChoiceOption("nearPoint", QObject::tr("Near to Point").toStdString(), QObject::tr("By distance from the Point, nearest first.").toStdString()));
    modes.push_back(ChoiceOption("byAttribute", QObject::tr("By Attribute").toStdString(), QObject::tr("By the value of an attribute, lowest first.").toStdString()));
    modes.push_back(ChoiceOption("reverse", QObject::tr("Reverse").toStdString(), QObject::tr("Last first.").toStdString()));
    modes.push_back(ChoiceOption("shift", QObject::tr("Shift").toStdString(), QObject::tr("Move every element back by the Offset, the first ones wrapping to the end.").toStdString()));

    return modes;
}
} // anonymous namespace

void
GeoSort::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    geoOpsAddSeparator(this, page, "pointsSeparator", tr("Points"));
    _pointSort = GeoAttribOps::geoOpsAddChoiceKnob(this, page, tr("Point Sort"), kGeoSortParamPointSort, tr("How to reorder the points."), sortModes(), 0);
    _pointAttribute = GeoAttribOps::geoOpsAddStringKnob(this, page, tr("Point Attribute"), kGeoSortParamPointAttribute,
                                                        tr("The point attribute to sort the points on."), "P");
    _pointComponent = GeoAttribOps::geoOpsAddIntKnob(this, page, tr("Point Component"), kGeoSortParamPointComponent,
                                                     tr("Which component of the point attribute to sort on, counting from 0."), 0, 0, GeoAttribute::kMaxTupleSize - 1, 3);
    _pointOffset = GeoAttribOps::geoOpsAddIntKnob(this, page, tr("Point Offset"), kGeoSortParamPointOffset,
                                                  tr("How many places Shift moves the points; negative moves them the other way."), 0, -1000000000, 1000000000, 100);
    _reversePoints = GeoAttribOps::geoOpsAddBoolKnob(this, page, tr("Reverse Points"), kGeoSortParamReversePoints,
                                                     tr("Reverse the point order after sorting."), false);

    geoOpsAddSeparator(this, page, "primitivesSeparator", tr("Primitives"));
    _primitiveSort = GeoAttribOps::geoOpsAddChoiceKnob(this, page, tr("Primitive Sort"), kGeoSortParamPrimitiveSort, tr("How to reorder the primitives."), sortModes(), 0);
    _primitiveAttribute = GeoAttribOps::geoOpsAddStringKnob(this, page, tr("Primitive Attribute"), kGeoSortParamPrimitiveAttribute,
                                                            tr("The primitive attribute to sort the primitives on."), std::string());
    _primitiveComponent = GeoAttribOps::geoOpsAddIntKnob(this, page, tr("Primitive Component"), kGeoSortParamPrimitiveComponent,
                                                         tr("Which component of the primitive attribute to sort on, counting from 0."), 0, 0, GeoAttribute::kMaxTupleSize - 1, 3);
    _primitiveOffset = GeoAttribOps::geoOpsAddIntKnob(this, page, tr("Primitive Offset"), kGeoSortParamPrimitiveOffset,
                                                      tr("How many places Shift moves the primitives; negative moves them the other way."), 0, -1000000000, 1000000000, 100);
    _reversePrimitives = GeoAttribOps::geoOpsAddBoolKnob(this, page, tr("Reverse Primitives"), kGeoSortParamReversePrimitives,
                                                         tr("Reverse the primitive order after sorting."), false);

    geoOpsAddSeparator(this, page, "sortInputsSeparator", tr("Sort Inputs"));
    _seed = GeoAttribOps::geoOpsAddIntKnob(this, page, tr("Seed"), kGeoSortParamSeed, tr("Picks the shuffle for Random."), 0, -1000000000, 1000000000, 100);
    _vector = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Vector"), kGeoSortParamVector,
                                                tr("The direction Along Vector measures in."), 3, 0., -1., 1.);
    _vector.lock()->setDefaultValue(1., 1);
    _point = GeoAttribOps::geoOpsAddDoubleKnob(this, page, tr("Point"), kGeoSortParamPoint,
                                               tr("The position Near to Point measures distance from."), 3, 0., -10., 10.);

    updateEnabled();
} // GeoSort::initializeKnobs

void
GeoSort::updateEnabled()
{
    const KnobChoicePtr pointSort = _pointSort.lock();
    const KnobChoicePtr primitiveSort = _primitiveSort.lock();
    const int p = pointSort ? pointSort->getValue() : 0;
    const int q = primitiveSort ? primitiveSort->getValue() : 0;
    auto setOn = [](const auto& weak, bool on) {
        if (const auto knob = weak.lock()) {
            knob->setAllDimensionsEnabled(on);
        }
    };
    setOn(_pointAttribute, p == (int)eGeoSortByAttribute);
    setOn(_pointComponent, p == (int)eGeoSortByAttribute);
    setOn(_pointOffset, p == (int)eGeoSortShift);
    setOn(_primitiveAttribute, q == (int)eGeoSortByAttribute);
    setOn(_primitiveComponent, q == (int)eGeoSortByAttribute);
    setOn(_primitiveOffset, q == (int)eGeoSortShift);
    setOn(_seed, p == (int)eGeoSortRandom || q == (int)eGeoSortRandom);
    setOn(_vector, p == (int)eGeoSortAlongVector || q == (int)eGeoSortAlongVector);
    setOn(_point, p == (int)eGeoSortNearPoint || q == (int)eGeoSortNearPoint);
}

void
GeoSort::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoSort::knobChanged(KnobI* k,
                     ValueChangedReasonEnum /*reason*/,
                     ViewSpec /*view*/,
                     double /*time*/,
                     bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr pointSort = _pointSort.lock();
    const KnobChoicePtr primitiveSort = _primitiveSort.lock();
    if ((pointSort && k == pointSort.get()) || (primitiveSort && k == primitiveSort.get())) {
        updateEnabled();

        return true;
    }

    return false;
}

GeoSortParams
GeoSort::readParams(double time,
                    ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoSortParams p;
    p.pointSort = (GeoSortModeEnum)std::clamp(valueAt<KnobChoice, int>(_pointSort, (int)p.pointSort, time, view), (int)eGeoSortNoChange, (int)eGeoSortShift);
    p.pointAttribute = valueAt<KnobString, std::string>(_pointAttribute, p.pointAttribute, time, view);
    p.pointComponent = valueAt<KnobInt, int>(_pointComponent, p.pointComponent, time, view);
    p.pointOffset = valueAt<KnobInt, int>(_pointOffset, p.pointOffset, time, view);
    p.reversePoints = valueAt<KnobBool, bool>(_reversePoints, p.reversePoints, time, view);
    p.primitiveSort = (GeoSortModeEnum)std::clamp(valueAt<KnobChoice, int>(_primitiveSort, (int)p.primitiveSort, time, view), (int)eGeoSortNoChange, (int)eGeoSortShift);
    p.primitiveAttribute = valueAt<KnobString, std::string>(_primitiveAttribute, p.primitiveAttribute, time, view);
    p.primitiveComponent = valueAt<KnobInt, int>(_primitiveComponent, p.primitiveComponent, time, view);
    p.primitiveOffset = valueAt<KnobInt, int>(_primitiveOffset, p.primitiveOffset, time, view);
    p.reversePrimitives = valueAt<KnobBool, bool>(_reversePrimitives, p.reversePrimitives, time, view);
    p.seed = valueAt<KnobInt, int>(_seed, p.seed, time, view);
    for (int d = 0; d < 3; ++d) {
        p.vector[(std::size_t)d] = valueAt<KnobDouble, double>(_vector, p.vector[(std::size_t)d], time, view, d);
        p.point[(std::size_t)d] = valueAt<KnobDouble, double>(_point, p.point[(std::size_t)d], time, view, d);
    }

    return p;
}

StatusEnum
GeoSort::renderGeometry(const GeoRenderActionArgs& args,
                        GeoDetailConstPtr* outputDetail,
                        std::string* errorMessage)
{
    const GeoDetailConstPtr input = args.getInputDetail(0);
    if (!input) {
        if (errorMessage) {
            *errorMessage = getScriptName_mt_safe() + ": no geometry on input " + getInputLabel(0);
        }

        return eStatusFailed;
    }
    const GeoSortParams params = readParams(args.time, args.view);
    GeoDetail sorted;
    if (!geoSort(*input, params, &sorted, errorMessage)) {
        return eStatusFailed;
    }
    *outputDetail = std::make_shared<const GeoDetail>(std::move(sorted));

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
