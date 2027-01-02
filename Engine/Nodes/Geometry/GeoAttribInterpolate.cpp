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

#include "GeoAttribInterpolate.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoCurveArc.h"
#include "Engine/Geo/GeoGroup.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoSampler.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/ParallelRenderArgs.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;

// The source elements one destination element reads, with their weights, per class. One is
// reused for every element.
struct Resolved {
    std::vector<GeoOffset> offsets[kGeoAttribClassCount];
    std::vector<double> weights[kGeoAttribClassCount];
    // Where the position is not the weighted sum of the corner points: a Bezier curve or a volume.
    std::optional<Vec3> exactPosition;
    // The weights before Pre-Scale and normalization, for the computed arrays.
    std::vector<GeoOffset> rawOffsets;
    std::vector<double> rawWeights;
    double fade = 1.;
    double total = 0.;

    void clear()
    {
        for (int c = 0; c < kGeoAttribClassCount; ++c) {
            offsets[c].clear();
            weights[c].clear();
        }
        exactPosition.reset();
        rawOffsets.clear();
        rawWeights.clear();
        fade = 1.;
        total = 0.;
    }
};

// What primitiveCornerWeights() builds once per Source primitive, however many elements read it.
struct PrimitiveCache {
    std::unordered_map<GeoOffset, std::vector<std::array<std::size_t, 3>>> triangles;
    std::unordered_map<GeoOffset, std::unique_ptr<GeoCurveArc>> arcs;
    std::vector<GeoSampleVec3> corners;
};

struct Binding {
    const GeoAttribute* source = nullptr;
    GeoAttribute* destination = nullptr;
};

struct PlannedAttribute {
    GeoAttribClassEnum from = eGeoAttribClassPoint;
    const GeoAttribute* source = nullptr;
    GeoAttributeDesc destinationDesc;
    bool create = false;
};

struct GroupBinding {
    GeoAttribClassEnum from = eGeoAttribClassPoint;
    const GeoElementGroup* source = nullptr;
    std::string name;
};

bool
isInteger(const GeoAttribute& attribute)
{
    return (attribute.storage() == eGeoStorageInt32) || (attribute.storage() == eGeoStorageInt64);
}

bool
isNumberStorage(const GeoAttribute& attribute)
{
    return isInteger(attribute) || (attribute.storage() == eGeoStorageFloat32) || (attribute.storage() == eGeoStorageFloat64);
}

void
readArray(const GeoAttribute& attribute,
          std::size_t offset,
          std::vector<double>& out)
{
    out.clear();
    switch (attribute.storage()) {
    case eGeoStorageInt32: {
        std::vector<std::int32_t> values;
        attribute.getArray(offset, values);
        out.assign(values.begin(), values.end());
        break;
    }
    case eGeoStorageInt64: {
        std::vector<std::int64_t> values;
        attribute.getArray(offset, values);
        for (std::int64_t v : values) {
            out.push_back((double)v);
        }
        break;
    }
    case eGeoStorageFloat32: {
        std::vector<float> values;
        attribute.getArray(offset, values);
        out.assign(values.begin(), values.end());
        break;
    }
    case eGeoStorageFloat64:
        attribute.getArray(offset, out);
        break;
    default:
        break;
    }
}

void
addWeight(std::vector<GeoOffset>& offsets,
          std::vector<double>& weights,
          GeoOffset offset,
          double weight)
{
    for (std::size_t i = 0; i < offsets.size(); ++i) {
        if (offsets[i] == offset) {
            weights[i] += weight;

            return;
        }
    }
    offsets.push_back(offset);
    weights.push_back(weight);
}

// The corner weights of a primitive at a parametric position, matching the uvw GeoScatter
// writes: barycentric on a triangle, bilinear on a quad, barycentric on the triangle numbered w of
// a larger polygon's triangulation, the fraction of the parameter range along a curve, and the
// index-space position in a volume.
bool
primitiveCornerWeights(const GeoDetail& source,
                       GeoOffset primitive,
                       const std::array<double, 3>& uvw,
                       PrimitiveCache& cache,
                       std::vector<GeoOffset>& vertices,
                       std::vector<double>& weights,
                       std::optional<Vec3>* exactPosition)
{
    vertices.clear();
    weights.clear();
    const GeoVertexRange range = source.primitiveVertices(primitive);
    if (range.count <= 0) {
        return false;
    }
    const double u = uvw[0];
    const double v = uvw[1];
    switch (source.primitiveType(primitive)) {
    case eGeoPrimitivePolygon: {
        if (range.count == 1) {
            vertices = { range.start };
            weights = { 1. };
        } else if (range.count == 2) {
            vertices = { range.start, range.start + 1 };
            weights = { 1. - u, u };
        } else if (range.count == 3) {
            vertices = { range.start, range.start + 1, range.start + 2 };
            weights = { 1. - u - v, u, v };
        } else if (range.count == 4) {
            vertices = { range.start, range.start + 1, range.start + 2, range.start + 3 };
            weights = { (1. - u) * (1. - v), u * (1. - v), u * v, (1. - u) * v };
        } else {
            auto found = cache.triangles.find(primitive);
            if (found == cache.triangles.end()) {
                cache.corners.resize((std::size_t)range.count);
                for (GeoOffset c = 0; c < range.count; ++c) {
                    cache.corners[(std::size_t)c] = source.pointPosition(source.vertexPoint(range.start + c));
                }
                found = cache.triangles.emplace(primitive, geoPolygonTriangles(cache.corners)).first;
            }
            const std::vector<std::array<std::size_t, 3>>& triangles = found->second;
            const double w = std::round(uvw[2]);
            if (!(w >= 0.) || (w >= (double)triangles.size())) {
                return false;
            }
            const std::array<std::size_t, 3>& t = triangles[(std::size_t)w];
            vertices = { range.start + (GeoOffset)t[0], range.start + (GeoOffset)t[1], range.start + (GeoOffset)t[2] };
            weights = { 1. - u - v, u, v };
        }

        return true;
    }
    case eGeoPrimitivePolyline:
    case eGeoPrimitiveBezierCurve: {
        std::unique_ptr<GeoCurveArc>& cached = cache.arcs[primitive];
        if (!cached) {
            cached = std::make_unique<GeoCurveArc>(source, primitive, false);
        }
        const GeoCurveArc& arc = *cached;
        if (!arc.valid()) {
            return false;
        }
        const GeoCurveSample sample = arc.atParameter(std::clamp(u, 0., 1.) * arc.parameterEnd());
        vertices = { range.start + sample.a, range.start + sample.b };
        weights = { 1. - sample.t, sample.t };
        if (arc.isBezier()) {
            *exactPosition = sample.position;
        }

        return true;
    }
    case eGeoPrimitiveVDB: {
        vertices = { range.start };
        weights = { 1. };
        if (const GeoVDBGridBaseConstPtr& grid = geoVDBGrid(source, primitive)) {
            const openvdb::Vec3d world = grid->transform().indexToWorld(openvdb::Vec3d(uvw[0], uvw[1], uvw[2]));
            *exactPosition = Vec3 { world[0], world[1], world[2] };
        }

        return true;
    }
    default:
        vertices = { range.start };
        weights = { 1. };

        return true;
    }
} // primitiveCornerWeights

// Fills the classes the primary class leads to: a vertex gives its point and primitive, a
// primitive corner its vertex, point and primitive. Points alone and primitives alone lead nowhere,
// as a point can have many vertices.
void
spreadFromVertices(const GeoDetail& source,
                   Resolved& r)
{
    const std::vector<GeoOffset>& vertices = r.offsets[eGeoAttribClassVertex];
    const std::vector<double>& weights = r.weights[eGeoAttribClassVertex];
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        addWeight(r.offsets[eGeoAttribClassPoint], r.weights[eGeoAttribClassPoint], source.vertexPoint(vertices[i]), weights[i]);
        addWeight(r.offsets[eGeoAttribClassPrimitive], r.weights[eGeoAttribClassPrimitive], source.vertexPrimitive(vertices[i]), weights[i]);
    }
}

std::vector<GeoOffset>
destinationElements(const GeoDetail& detail,
                    GeoAttribClassEnum cls,
                    const std::string& group,
                    std::string* error,
                    bool* ok)
{
    std::vector<GeoOffset> out;
    *ok = true;
    if (cls == eGeoAttribClassDetail) {
        out.push_back(0);

        return out;
    }
    GeoElementMask mask;
    if (!geoSelectGroupAs(detail, group, geoSelectionClassOf(cls), &mask, error)) {
        *ok = false;

        return out;
    }
    detail.indexMap(cls).forEachLive([&](GeoIndex, GeoOffset offset) {
        if (mask[(std::size_t)offset]) {
            out.push_back(offset);
        }
    });

    return out;
}

const char*
className(GeoAttribClassEnum cls)
{
    switch (cls) {
    case eGeoAttribClassPoint:
        return "point";
    case eGeoAttribClassVertex:
        return "vertex";
    case eGeoAttribClassPrimitive:
        return "primitive";
    default:
        return "detail";
    }
}
} // anonymous namespace

bool
geoAttribInterpolate(GeoDetailBuilder& builder,
                     const GeoDetail& source,
                     const GeoAttribInterpolateParams& params,
                     std::string* errorMessage,
                     std::string* warningMessage,
                     const std::function<bool()>& aborted)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };
    const GeoAttribClassEnum to = params.interpolateTo;
    const bool byUVW = params.interpolateBy == eGeoAttribInterpolateByPrimitiveUVW;
    const std::string toName = className(to);

    bool selected = true;
    const std::vector<GeoOffset> elements = destinationElements(builder.detail(), to, params.group, errorMessage, &selected);
    if (!selected) {
        return false;
    }

    const GeoAttribute* numbers = builder.detail().findAttribute(to, params.elementNumbersAttribute);
    const GeoAttribute* weightsIn = builder.detail().findAttribute(to, params.weightsAttribute);
    if (numbers) {
        if (!isInteger(*numbers) || (numbers->isArray() == byUVW)) {
            return fail("The " + toName + " attribute \"" + params.elementNumbersAttribute + "\" must hold "
                        + (byUVW ? "one whole number" : "an array of whole numbers") + " for each element.");
        }
    }
    if (weightsIn) {
        if (!isNumberStorage(*weightsIn) || (weightsIn->isArray() == byUVW)) {
            return fail("The " + toName + " attribute \"" + params.weightsAttribute + "\" must hold "
                        + (byUVW ? "a numeric (u, v, w) position" : "an array of numeric weights") + " for each element.");
        }
    }

    const bool compute = byUVW && (params.computeWeights != eGeoAttribInterpolateComputeNone);
    std::set<std::string> reserved = { params.elementNumbersAttribute, params.weightsAttribute };
    if (compute) {
        reserved.insert(params.computedNumbersAttribute);
        reserved.insert(params.computedWeightsAttribute);
    }

    bool reads[kGeoAttribClassCount] = { false, false, false, true };
    switch (params.interpolateBy) {
    case eGeoAttribInterpolateByPrimitiveUVW:
    case eGeoAttribInterpolateByVertexWeights:
        reads[eGeoAttribClassPoint] = reads[eGeoAttribClassVertex] = reads[eGeoAttribClassPrimitive] = true;
        break;
    case eGeoAttribInterpolateByPointWeights:
        reads[eGeoAttribClassPoint] = true;
        break;
    case eGeoAttribInterpolateByPrimitiveWeights:
        reads[eGeoAttribClassPrimitive] = true;
        break;
    }

    // A name on several source classes is taken once, from the most specific class.
    const std::array<std::pair<GeoAttribClassEnum, const std::string*>, 4> patterns = { {
        { eGeoAttribClassVertex, &params.vertexAttributes },
        { eGeoAttribClassPoint, &params.pointAttributes },
        { eGeoAttribClassPrimitive, &params.primitiveAttributes },
        { eGeoAttribClassDetail, &params.detailAttributes },
    } };
    std::vector<PlannedAttribute> planned;
    std::set<std::string> taken;
    const GeoAttribute* sourcePosition = nullptr;
    for (const auto& [cls, pattern] : patterns) {
        if (!reads[cls]) {
            continue;
        }
        for (std::size_t i = 0; i < source.attributeCount(cls); ++i) {
            const GeoAttribute& attribute = source.attribute(cls, i);
            const std::string& name = attribute.name();
            if (reserved.count(name) || taken.count(name) || !geoNameMatchesPattern(*pattern, name)) {
                continue;
            }
            if ((cls == eGeoAttribClassPoint) && (name == GeoDetail::kPositionName)) {
                if (to == eGeoAttribClassPoint) {
                    sourcePosition = &attribute;
                    taken.insert(name);
                }
                continue;
            }
            const GeoAttribute* existing = builder.detail().findAttribute(to, name);
            if (existing && !geoPromotedDesc(existing->desc(), attribute.desc())) {
                return fail("Cannot interpolate the attribute \"" + name + "\": the source's is " + geoKindOf(attribute.desc())
                            + " but the destination's is " + geoKindOf(existing->desc()) + ".");
            }
            taken.insert(name);
            planned.push_back({ cls, &attribute, existing ? existing->desc() : attribute.desc(), existing == nullptr });
        }
    }

    std::vector<GroupBinding> groupBindings;
    if (params.matchGroups && (to != eGeoAttribClassDetail)) {
        std::set<std::string> takenGroups;
        for (const auto& [cls, pattern] : patterns) {
            if (!reads[cls] || (cls == eGeoAttribClassDetail)) {
                continue;
            }
            for (const std::string& name : source.groupNames(cls)) {
                if (takenGroups.count(name) || !geoNameMatchesPattern(*pattern, name)) {
                    continue;
                }
                if (const GeoElementGroup* group = source.findGroup(cls, name)) {
                    takenGroups.insert(name);
                    groupBindings.push_back({ cls, group, name });
                }
            }
        }
    }

    const double preScale = params.preScale;
    const double threshold = params.threshold;
    const double keep = std::clamp(params.blend, 0., 1.);
    const std::string numbersName = params.elementNumbersAttribute;
    const std::string weightsName = params.weightsAttribute;
    const bool haveInputs = (numbers != nullptr) && (weightsIn != nullptr);
    // A computed array replacing the numbers or weights it is computed from is written once every
    // element has been read.
    const bool bufferComputed = compute
        && ((params.computedNumbersAttribute == numbersName) || (params.computedNumbersAttribute == weightsName)
            || (params.computedWeightsAttribute == numbersName) || (params.computedWeightsAttribute == weightsName));

    for (const PlannedAttribute& p : planned) {
        if (p.create) {
            GeoAttribute& created = geoConformAttribute(builder, to, p.destinationDesc);
            geoFillWithDefaultOf(*p.source, created, 0, created.size());
        }
    }
    const GeoAttributeDesc computedNumbersDesc { params.computedNumbersAttribute, eGeoStorageInt32, 1, eGeoTypeInfoNone, true };
    const GeoAttributeDesc computedWeightsDesc { params.computedWeightsAttribute, eGeoStorageFloat32, 1, eGeoTypeInfoNone, true };
    if (compute && !bufferComputed) {
        geoConformAttribute(builder, to, computedNumbersDesc);
        geoConformAttribute(builder, to, computedWeightsDesc);
    }
    std::vector<std::pair<GeoAttribClassEnum, GeoElementGroup*>> groupDestinations;
    for (const GroupBinding& g : groupBindings) {
        GeoElementGroup* destination = builder.groupForWriting(to, g.name);
        if (!destination) {
            destination = &builder.addGroup(to, g.name);
        }
        groupDestinations.push_back({ g.from, destination });
    }
    std::vector<std::pair<GeoAttribClassEnum, Binding>> bindings;
    for (const PlannedAttribute& p : planned) {
        if (GeoAttribute* destination = builder.attributeForWriting(to, p.destinationDesc.name)) {
            bindings.push_back({ p.from, Binding { p.source, destination } });
        }
    }
    GeoAttribute* destinationPosition = sourcePosition ? &builder.positionForWriting() : nullptr;
    GeoAttribute* computedNumbers = (compute && !bufferComputed) ? builder.attributeForWriting(to, params.computedNumbersAttribute) : nullptr;
    GeoAttribute* computedWeights = (compute && !bufferComputed) ? builder.attributeForWriting(to, params.computedWeightsAttribute) : nullptr;
    numbers = builder.detail().findAttribute(to, numbersName);
    weightsIn = builder.detail().findAttribute(to, weightsName);

    const GeoAttribClassEnum named = byUVW                             ? eGeoAttribClassPrimitive
        : params.interpolateBy == eGeoAttribInterpolateByPointWeights  ? eGeoAttribClassPoint
        : params.interpolateBy == eGeoAttribInterpolateByVertexWeights ? eGeoAttribClassVertex
                                                                       : eGeoAttribClassPrimitive;
    const GeoIndexMap& sourceMap = source.indexMap(named);
    const GeoIndexMap& computedMap = source.indexMap(params.computeWeights == eGeoAttribInterpolateComputePointNumbers ? eGeoAttribClassPoint : eGeoAttribClassVertex);
    std::size_t missing = 0;
    std::size_t outOfRange = 0;
    std::size_t mismatched = 0;
    std::size_t weightless = 0;
    PrimitiveCache cache;
    Resolved r;
    double tuple[GeoAttribute::kMaxTupleSize];
    std::vector<double> numberList;
    std::vector<double> weightList;
    std::vector<std::int32_t> numberValues;
    std::vector<float> weightValues;
    std::vector<std::vector<std::int32_t>> bufferedNumbers(bufferComputed ? elements.size() : 0);
    std::vector<std::vector<float>> bufferedWeights(bufferComputed ? elements.size() : 0);

    // Reads element e's numbers and weights into r; false when the element keeps its values.
    auto resolve = [&](std::size_t offset) {
        if (!haveInputs) {
            ++missing;

            return false;
        }
        if (byUVW) {
            geoReadNumeric(*numbers, offset, std::span<double>(tuple, (std::size_t)numbers->tupleSize()));
            const GeoOffset primitive = sourceMap.offsetFromIndex((GeoIndex)tuple[0]);
            if (primitive == GeoIndexMap::kInvalidOffset) {
                ++outOfRange;

                return false;
            }
            geoReadNumeric(*weightsIn, offset, std::span<double>(tuple, (std::size_t)weightsIn->tupleSize()));
            std::array<double, 3> uvw = { 0., 0., 0. };
            for (int c = 0; c < std::min(3, weightsIn->tupleSize()); ++c) {
                uvw[(std::size_t)c] = tuple[c];
            }
            std::vector<GeoOffset>& vertices = r.offsets[eGeoAttribClassVertex];
            std::vector<double>& cornerWeights = r.weights[eGeoAttribClassVertex];
            if (!primitiveCornerWeights(source, primitive, uvw, cache, vertices, cornerWeights, &r.exactPosition)) {
                ++outOfRange;

                return false;
            }
            if (compute) {
                for (std::size_t i = 0; i < vertices.size(); ++i) {
                    const GeoOffset element = params.computeWeights == eGeoAttribInterpolateComputePointNumbers ? source.vertexPoint(vertices[i]) : vertices[i];
                    addWeight(r.rawOffsets, r.rawWeights, element, cornerWeights[i]);
                }
            }
            for (double& w : cornerWeights) {
                w *= preScale;
            }
            spreadFromVertices(source, r);
        } else {
            readArray(*numbers, offset, numberList);
            readArray(*weightsIn, offset, weightList);
            if (numberList.size() != weightList.size()) {
                ++mismatched;

                return false;
            }
            std::vector<GeoOffset>& list = r.offsets[named];
            std::vector<double>& listWeights = r.weights[named];
            for (std::size_t i = 0; i < numberList.size(); ++i) {
                const GeoOffset element = sourceMap.offsetFromIndex((GeoIndex)numberList[i]);
                if (element == GeoIndexMap::kInvalidOffset) {
                    ++outOfRange;
                    list.clear();
                    listWeights.clear();

                    return false;
                }
                addWeight(list, listWeights, element, weightList[i] * preScale);
            }
            if (named == eGeoAttribClassVertex) {
                spreadFromVertices(source, r);
            }
        }
        double total = 0.;
        for (double w : r.weights[byUVW ? eGeoAttribClassVertex : named]) {
            total += w;
        }
        r.total = total;
        if (params.normalizeWeights) {
            if (!(total > 0.)) {
                ++weightless;

                return false;
            }
            for (auto& classWeights : r.weights) {
                for (double& w : classWeights) {
                    w /= total;
                }
            }
            r.fade = (threshold > 0. ? std::min(1., total / threshold) : 1.) * (1. - keep);
            r.total = 1.;
        }

        return true;
    };

    const GeoOffset detailOffset = 0;
    for (std::size_t e = 0; e < elements.size(); ++e) {
        if (((e & 0xfff) == 0) && aborted && aborted()) {
            return fail("Aborted.");
        }
        const std::size_t offset = (std::size_t)elements[e];
        r.clear();
        const bool valid = resolve(offset);
        if (compute) {
            numberValues.clear();
            for (GeoOffset o : r.rawOffsets) {
                numberValues.push_back((std::int32_t)computedMap.indexFromOffset(o));
            }
            weightValues.assign(r.rawWeights.begin(), r.rawWeights.end());
            if (bufferComputed) {
                bufferedNumbers[e] = numberValues;
                bufferedWeights[e] = weightValues;
            } else {
                computedNumbers->setArray<std::int32_t>(offset, numberValues);
                computedWeights->setArray<float>(offset, weightValues);
            }
        }
        if (!valid) {
            continue;
        }
        for (const auto& [from, b] : bindings) {
            if (from == eGeoAttribClassDetail) {
                const double total = r.total;
                geoTransferBlended(*b.destination, offset, *b.source, std::span<const GeoOffset>(&detailOffset, 1), std::span<const double>(&total, 1), r.fade);
            } else {
                geoTransferBlended(*b.destination, offset, *b.source, r.offsets[from], r.weights[from], r.fade);
            }
        }
        if (destinationPosition) {
            Vec3 target { 0., 0., 0. };
            if (r.exactPosition) {
                target = *r.exactPosition;
                if (params.normalizeWeights || (preScale != 1.)) {
                    for (double& c : target) {
                        c *= r.total;
                    }
                }
            } else {
                const std::vector<GeoOffset>& points = r.offsets[eGeoAttribClassPoint];
                const std::vector<double>& pointWeights = r.weights[eGeoAttribClassPoint];
                for (std::size_t i = 0; i < points.size(); ++i) {
                    const Vec3 p = source.pointPosition(points[i]);
                    for (int c = 0; c < 3; ++c) {
                        target[(std::size_t)c] += pointWeights[i] * p[(std::size_t)c];
                    }
                }
            }
            double current[3];
            geoReadNumeric(*destinationPosition, offset, std::span<double>(current, 3));
            for (int c = 0; c < 3; ++c) {
                current[c] += (target[(std::size_t)c] - current[c]) * r.fade;
            }
            geoWriteNumeric(*destinationPosition, offset, std::span<const double>(current, 3));
        }
        if (r.fade >= 0.5) {
            for (std::size_t g = 0; g < groupDestinations.size(); ++g) {
                const std::vector<GeoOffset>& from = r.offsets[groupDestinations[g].first];
                const std::vector<double>& weights = r.weights[groupDestinations[g].first];
                double all = 0.;
                double members = 0.;
                for (std::size_t i = 0; i < from.size(); ++i) {
                    all += weights[i];
                    if (groupBindings[g].source->contains(from[i])) {
                        members += weights[i];
                    }
                }
                if (all > 0.) {
                    groupDestinations[g].second->set(elements[e], members >= 0.5 * all);
                }
            }
        }
    }

    if (bufferComputed) {
        GeoAttribute& numbersOut = geoConformAttribute(builder, to, computedNumbersDesc);
        for (std::size_t e = 0; e < elements.size(); ++e) {
            numbersOut.setArray<std::int32_t>((std::size_t)elements[e], bufferedNumbers[e]);
        }
        GeoAttribute& weightsOut = geoConformAttribute(builder, to, computedWeightsDesc);
        for (std::size_t e = 0; e < elements.size(); ++e) {
            weightsOut.setArray<float>((std::size_t)elements[e], bufferedWeights[e]);
        }
    }

    if (warningMessage) {
        warningMessage->clear();
        auto note = [warningMessage](std::size_t count, const std::string& what) {
            if (count == 0) {
                return;
            }
            if (!warningMessage->empty()) {
                *warningMessage += " ";
            }
            *warningMessage += std::to_string(count) + " " + what;
        };
        if (missing > 0) {
            std::string names;
            if (!numbers) {
                names = "\"" + numbersName + "\"";
            }
            if (!weightsIn) {
                names += (names.empty() ? "\"" : " and \"") + weightsName + "\"";
            }
            note(missing, "elements kept their values: the destination has no " + toName + " attribute " + names + ".");
        }
        note(outOfRange, "elements kept their values: they name source elements that do not exist.");
        note(mismatched, "elements kept their values: their numbers and weights arrays differ in length.");
        note(weightless, "elements kept their values: their weights sum to zero or less, so they cannot be normalized.");
    }

    return true;
} // geoAttribInterpolate

GeoAttribInterpolate::GeoAttribInterpolate(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoAttribInterpolate::~GeoAttribInterpolate()
{
}

const NodeSpec*
GeoAttribInterpolate::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoAttribInterpolate::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());
    const QString patternHelp = tr("Attribute names separated by spaces. * and ? are wildcards and a name starting with ^ is left out.");

    _group.declare(this, page, kGeoAttribInterpolateParamGroup, nullptr, { { eGeoSelectionClassPoints, eGeoSelectionClassVertices, eGeoSelectionClassPrimitives }, eGeoSelectionClassPoints },
                   tr("The Destination elements that receive interpolated values, read in the Interpolate To class."));
    _group.setClassKnob(kGeoAttribInterpolateParamInterpolateTo);
    _interpolateTo = geoOpsAddChoiceKnob(this, page, tr("Interpolate To"), kGeoAttribInterpolateParamInterpolateTo,
                                         tr("The kind of Destination element that receives the values and holds the number and weight attributes."),
                                         attributeClassOptions(), 0);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("primitiveNumberAndUVW", tr("Primitive Number And UVW").toStdString(),
                                       tr("Element Numbers Attribute holds one Source primitive number and Weights Attribute a position on that "
                                          "primitive, as GeoScatter writes them.")
                                           .toStdString()));
        options.push_back(ChoiceOption("pointNumbersAndWeights", tr("Point Numbers And Weights").toStdString(),
                                       tr("Element Numbers Attribute holds an array of Source point numbers and Weights Attribute an array of "
                                          "their weights. Only point and detail attributes can be read.")
                                           .toStdString()));
        options.push_back(ChoiceOption("vertexNumbersAndWeights", tr("Vertex Numbers And Weights").toStdString(),
                                       tr("Element Numbers Attribute holds an array of Source vertex numbers and Weights Attribute an array of "
                                          "their weights. The vertices' points and primitives give the point and primitive attributes.")
                                           .toStdString()));
        options.push_back(ChoiceOption("primitiveNumbersAndWeights", tr("Primitive Numbers And Weights").toStdString(),
                                       tr("Element Numbers Attribute holds an array of Source primitive numbers and Weights Attribute an array "
                                          "of their weights. Only primitive and detail attributes can be read.")
                                           .toStdString()));
        _interpolateBy = geoOpsAddChoiceKnob(this, page, tr("Interpolate By"), kGeoAttribInterpolateParamInterpolateBy,
                                             tr("What the Destination's number and weight attributes describe."), options, 0);
    }
    _elementNumbersAttribute = geoOpsAddStringKnob(this, page, tr("Element Numbers Attribute"), kGeoAttribInterpolateParamElementNumbersAttribute,
                                                   tr("The Destination attribute, of the Interpolate To class, naming the Source elements to read: "
                                                      "a whole number for Primitive Number And UVW, an array of whole numbers otherwise. Numbers "
                                                      "count the Source's elements from 0."),
                                                   "sourceprim");
    _weightsAttribute = geoOpsAddStringKnob(this, page, tr("Weights Attribute"), kGeoAttribInterpolateParamWeightsAttribute,
                                            tr("The Destination attribute, of the Interpolate To class, holding where or how much to read: the "
                                               "(u, v, w) position on the primitive for Primitive Number And UVW, an array of weights matching "
                                               "the numbers otherwise. On a triangle (u, v) are barycentric, on a quad bilinear, on a larger "
                                               "polygon barycentric on the triangle numbered w of its triangulation (a deformation that changes "
                                               "the polygon's convexity renumbers them; triangulate before scattering to avoid it), along a "
                                               "curve u is the "
                                               "fraction of its parameter range, and in a volume (u, v, w) is the voxel index position."),
                                            "sourceprimuv");

    geoOpsAddSeparator(this, page, "attributesSeparator");
    _pointAttributes = geoOpsAddStringKnob(this, page, tr("Point Attributes"), kGeoAttribInterpolateParamPointAttributes,
                                           tr("The Source point attributes to interpolate. P moves the points when interpolating to points. ") + patternHelp,
                                           "*");
    _vertexAttributes = geoOpsAddStringKnob(this, page, tr("Vertex Attributes"), kGeoAttribInterpolateParamVertexAttributes,
                                            tr("The Source vertex attributes to interpolate. A name on several classes is read from the vertices "
                                               "first, then the points, then the primitives. ")
                                                + patternHelp,
                                            "*");
    _primitiveAttributes = geoOpsAddStringKnob(this, page, tr("Primitive Attributes"), kGeoAttribInterpolateParamPrimitiveAttributes,
                                               tr("The Source primitive attributes to interpolate. ") + patternHelp, "*");
    _detailAttributes = geoOpsAddStringKnob(this, page, tr("Detail Attributes"), kGeoAttribInterpolateParamDetailAttributes,
                                            tr("The Source detail attributes to write, multiplied by the total weight. ") + patternHelp,
                                            std::string());
    _matchGroups = geoOpsAddBoolKnob(this, page, tr("Match Groups"), kGeoAttribInterpolateParamMatchGroups,
                                     tr("Also interpolate the Source groups whose names match the point, vertex and primitive patterns: an "
                                        "element joins a group when at least half its weight lies on members."),
                                     false);

    geoOpsAddSeparator(this, page, "computeSeparator");
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("none", tr("None").toStdString(), tr("Write no arrays.").toStdString()));
        options.push_back(ChoiceOption("pointNumbers", tr("Point Numbers").toStdString(),
                                       tr("Write the Source point numbers and weights each element reads.").toStdString()));
        options.push_back(ChoiceOption("vertexNumbers", tr("Vertex Numbers").toStdString(),
                                       tr("Write the Source vertex numbers and weights each element reads.").toStdString()));
        _computeWeights = geoOpsAddChoiceKnob(this, page, tr("Compute Weights"), kGeoAttribInterpolateParamComputeWeights,
                                              tr("With Primitive Number And UVW, write array attributes with the numbers and weights the "
                                                 "interpolation uses. Fed back with Point Numbers And Weights or Vertex Numbers And Weights, "
                                                 "they give the same result on polygons and polylines. On Bezier curves and volumes P "
                                                 "is evaluated on the curve or in the volume, which the arrays cannot reproduce."),
                                              options, 0);
    }
    _computedNumbersAttribute = geoOpsAddStringKnob(this, page, tr("Computed Numbers Attribute"), kGeoAttribInterpolateParamComputedNumbersAttribute,
                                                    tr("The integer array attribute Compute Weights writes the numbers to."), "sourceelemnums");
    _computedWeightsAttribute = geoOpsAddStringKnob(this, page, tr("Computed Weights Attribute"), kGeoAttribInterpolateParamComputedWeightsAttribute,
                                                    tr("The float array attribute Compute Weights writes the weights to."), "sourceelemweights");

    geoOpsAddSeparator(this, page, "weightsSeparator");
    _preScale = geoOpsAddDoubleKnob(this, page, tr("Pre Scale"), kGeoAttribInterpolateParamPreScale,
                                    tr("Multiplies the weights before they are used, and before Normalize Weights."), 1, 1., 0., 2.);
    _normalizeWeights = geoOpsAddBoolKnob(this, page, tr("Normalize Weights"), kGeoAttribInterpolateParamNormalizeWeights,
                                          tr("Divide each element's weights by their total so they sum to one."), false);
    _threshold = geoOpsAddDoubleKnob(this, page, tr("Threshold"), kGeoAttribInterpolateParamThreshold,
                                     tr("With Normalize Weights, the total weight that takes the new values in full. A smaller total "
                                        "takes that share of them, mixed with the existing values."),
                                     1, 1., 0., 2.);
    _blend = geoOpsAddDoubleKnob(this, page, tr("Blend"), kGeoAttribInterpolateParamBlend,
                                 tr("With Normalize Weights, the share of each element's existing values kept in the mix."), 1, 0., 0., 1.);
    if (const KnobDoublePtr blend = _blend.lock()) {
        blend->setMinimum(0.);
        blend->setMaximum(1.);
    }

    updateEnabled();
} // GeoAttribInterpolate::initializeKnobs

void
GeoAttribInterpolate::updateEnabled()
{
    const KnobChoicePtr by = _interpolateBy.lock();
    const bool byUVW = !by || (by->getValue() == (int)eGeoAttribInterpolateByPrimitiveUVW);
    const KnobChoicePtr compute = _computeWeights.lock();
    const bool computing = byUVW && compute && (compute->getValue() != (int)eGeoAttribInterpolateComputeNone);
    if (compute) {
        compute->setAllDimensionsEnabled(byUVW);
    }
    if (const KnobStringPtr knob = _computedNumbersAttribute.lock()) {
        knob->setAllDimensionsEnabled(computing);
    }
    if (const KnobStringPtr knob = _computedWeightsAttribute.lock()) {
        knob->setAllDimensionsEnabled(computing);
    }
    const KnobBoolPtr normalize = _normalizeWeights.lock();
    const bool normalizing = normalize && normalize->getValue();
    if (const KnobDoublePtr knob = _threshold.lock()) {
        knob->setAllDimensionsEnabled(normalizing);
    }
    if (const KnobDoublePtr knob = _blend.lock()) {
        knob->setAllDimensionsEnabled(normalizing);
    }
    const KnobChoicePtr to = _interpolateTo.lock();
    if (const KnobStringPtr group = _group.groupKnob()) {
        group->setAllDimensionsEnabled(!to || (GeoAttribOps::attributeClassFromIndex(to->getValue()) != eGeoAttribClassDetail));
    }
}

void
GeoAttribInterpolate::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoAttribInterpolate::knobChanged(KnobI* k,
                                  ValueChangedReasonEnum /*reason*/,
                                  ViewSpec /*view*/,
                                  double /*time*/,
                                  bool /*originatedFromMainThread*/)
{
    const KnobIPtr watched[] = { _interpolateTo.lock(), _interpolateBy.lock(), _computeWeights.lock(), _normalizeWeights.lock() };
    for (const KnobIPtr& knob : watched) {
        if (knob && (k == knob.get())) {
            updateEnabled();

            return true;
        }
    }

    return false;
}

GeoAttribInterpolateParams
GeoAttribInterpolate::readParams(double time,
                                 ViewSpec view) const
{
    using GeoAttribOps::valueAt;

    GeoAttribInterpolateParams p;
    auto text = [time, view](const KnobStringWPtr& weak,
                             std::string* out) {
        if (const KnobStringPtr knob = weak.lock()) {
            *out = knob->getValueAtTime(time, 0, view);
        }
    };
    p.group = _group.pattern(time, view);
    p.interpolateTo = GeoAttribOps::attributeClassFromIndex(valueAt(_interpolateTo, 0, time, view));
    const int by = valueAt(_interpolateBy, 0, time, view);
    if ((by >= (int)eGeoAttribInterpolateByPrimitiveUVW) && (by <= (int)eGeoAttribInterpolateByPrimitiveWeights)) {
        p.interpolateBy = (GeoAttribInterpolateByEnum)by;
    }
    text(_elementNumbersAttribute, &p.elementNumbersAttribute);
    text(_weightsAttribute, &p.weightsAttribute);
    text(_pointAttributes, &p.pointAttributes);
    text(_vertexAttributes, &p.vertexAttributes);
    text(_primitiveAttributes, &p.primitiveAttributes);
    text(_detailAttributes, &p.detailAttributes);
    p.matchGroups = valueAt(_matchGroups, false, time, view);
    const int compute = valueAt(_computeWeights, 0, time, view);
    if ((compute >= (int)eGeoAttribInterpolateComputeNone) && (compute <= (int)eGeoAttribInterpolateComputeVertexNumbers)) {
        p.computeWeights = (GeoAttribInterpolateComputeEnum)compute;
    }
    text(_computedNumbersAttribute, &p.computedNumbersAttribute);
    text(_computedWeightsAttribute, &p.computedWeightsAttribute);
    p.preScale = valueAt(_preScale, 1., time, view);
    p.normalizeWeights = valueAt(_normalizeWeights, false, time, view);
    p.threshold = valueAt(_threshold, 1., time, view);
    p.blend = valueAt(_blend, 0., time, view);

    return p;
}

StatusEnum
GeoAttribInterpolate::renderGeometry(const GeoRenderActionArgs& args,
                                     GeoDetailConstPtr* outputDetail,
                                     std::string* errorMessage)
{
    const GeoDetailConstPtr source = args.getInputDetail(1);
    if (!source || !args.getInputDetail(0)) {
        if (errorMessage) {
            *errorMessage = tr("GeoAttribInterpolate needs geometry on both its Destination and Source inputs.").toStdString();
        }

        return eStatusFailed;
    }
    const GeoAttribInterpolateParams params = readParams(args.time, args.view);
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    const AbortableRenderInfoPtr render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    std::function<bool()> aborted;
    if (render) {
        aborted = [render]() {
            return render->isAborted();
        };
    }
    std::string warning;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&source, &params, &warning, &aborted](GeoDetailBuilder& detail, std::string* error) { return geoAttribInterpolate(detail, *source, params, error, &warning, aborted) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
    if ((status == eStatusOK) && !warning.empty()) {
        setPersistentMessage(eMessageTypeWarning, warning);
    } else {
        clearPersistentMessage(false);
    }

    return status;
}

NATRON_NAMESPACE_EXIT
