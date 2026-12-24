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

#include "GeoFuse.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoConnectivity.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPage.h"
#include "Engine/Geo/GeoPointTree.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoNormals.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr GeoReduceMethodEnum kOutputMethods[kGeoFuseOutputValueCount] = {
    eGeoReduceAverage,
    eGeoReduceFirstMatch,
    eGeoReduceLastMatch,
    eGeoReduceMaximum,
    eGeoReduceMinimum,
    eGeoReduceMode,
    eGeoReduceMedian,
    eGeoReduceSum,
    eGeoReduceSumOfSquares,
    eGeoReduceRootMeanSquare,
    eGeoReduceWeightedAverage,
    eGeoReduceWeightedSum,
    eGeoReduceMinimumWeight,
    eGeoReduceMaximumWeight,
    eGeoReduceConcatenate,
    eGeoReduceConcatenateInWeightOrder,
};

constexpr const char* kOutputLabels[kGeoFuseOutputValueCount] = {
    "Average Value",
    "Least Point Number",
    "Greatest Point Number",
    "Maximum",
    "Minimum",
    "Mode",
    "Median",
    "Sum",
    "Sum of Squares",
    "Root Mean Square",
    "Weighted Average",
    "Weighted Sum",
    "Minimum Weight",
    "Maximum Weight",
    "Concatenate",
    "Concatenate in Weight Order",
};

constexpr const char* kOutputIds[kGeoFuseOutputValueCount] = {
    "average",
    "leastPointNumber",
    "greatestPointNumber",
    "maximum",
    "minimum",
    "mode",
    "median",
    "sum",
    "sumOfSquares",
    "rootMeanSquare",
    "weightedAverage",
    "weightedSum",
    "minimumWeight",
    "maximumWeight",
    "concatenate",
    "concatenateInWeightOrder",
};

template <typename T>
T
valueAt(const std::weak_ptr<Knob<T>>& knob,
        T fallback,
        double time,
        ViewSpec view,
        int dimension = 0)
{
    if (const std::shared_ptr<Knob<T>> locked = knob.lock()) {
        return locked->getValueAtTime(time, dimension, view);
    }

    return fallback;
}

bool
isNumeric(GeoStorageEnum storage)
{
    return storage == eGeoStorageInt32 || storage == eGeoStorageInt64 || storage == eGeoStorageFloat32 || storage == eGeoStorageFloat64;
}

double
numericComponent(const GeoAttribute& a,
                 std::size_t offset,
                 int component)
{
    switch (a.storage()) {
    case eGeoStorageInt32:
        return double(a.get<std::int32_t>(offset, component));
    case eGeoStorageInt64:
        return double(a.get<std::int64_t>(offset, component));
    case eGeoStorageFloat32:
        return double(a.get<float>(offset, component));
    case eGeoStorageFloat64:
        return a.get<double>(offset, component);
    case eGeoStorageString:
    case eGeoStorageDict:
        break;
    }

    return 0.;
}

std::array<double, 3>
tuple3(const GeoAttribute& a,
       std::size_t offset)
{
    return { numericComponent(a, offset, 0), numericComponent(a, offset, 1), numericComponent(a, offset, 2) };
}

void
setTuple3(GeoAttribute& a,
          std::size_t offset,
          const std::array<double, 3>& v)
{
    for (int c = 0; c < 3; ++c) {
        if (a.storage() == eGeoStorageFloat64) {
            a.set<double>(offset, v[std::size_t(c)], c);
        } else {
            a.set<float>(offset, float(v[std::size_t(c)]), c);
        }
    }
}

bool
isFloatTuple3(const GeoAttribute& a)
{
    return (a.storage() == eGeoStorageFloat32 || a.storage() == eGeoStorageFloat64) && a.tupleSize() == 3 && !a.isArray();
}

// Clusters as compressed rows: cluster c holds members[start[c] .. start[c + 1]), ascending point
// numbers, and gathers onto source point dest[c]; target[c] is the target geometry's point number
// with a target geometry, dest[c] otherwise.
struct Clusters {
    std::vector<std::size_t> start { 0 };
    std::vector<GeoIndex> members;
    std::vector<GeoIndex> dest;
    std::vector<GeoIndex> target;

    std::size_t count() const
    {
        return dest.size();
    }

    std::span<const GeoIndex> of(std::size_t c) const
    {
        return std::span<const GeoIndex>(members).subspan(start[c], start[c + 1] - start[c]);
    }
};

void
recomputeNormals(GeoDetailBuilder& builder,
                 GeoAttribClassEnum cls,
                 std::span<const GeoOffset> elements,
                 std::vector<std::string>* warnings)
{
    const GeoAttribute* existing = builder.detail().findAttribute(cls, "N");
    if (!existing || elements.empty()) {
        return;
    }
    if (!isFloatTuple3(*existing)) {
        if (warnings) {
            warnings->push_back(std::string("N on the ") + (cls == eGeoAttribClassPoint ? "points" : "vertices") + " is not a float vector, so it was not recomputed.");
        }

        return;
    }
    GeoDetailBuilder scratch(builder.detail());
    GeoNormalsParams params;
    params.target = cls == eGeoAttribClassPoint ? eGeoNormalsTargetPoints : eGeoNormalsTargetVertices;
    if (!GeoNormals::computeNormals(scratch, params, nullptr)) {
        return;
    }
    const GeoAttribute* fresh = scratch.detail().findAttribute(cls, "N");
    GeoAttribute* out = builder.attributeForWriting(cls, "N");
    if (!fresh || !out) {
        return;
    }
    for (const GeoOffset e : elements) {
        setTuple3(*out, std::size_t(e), tuple3(*fresh, std::size_t(e)));
    }
}

void
compressClusters(const std::vector<GeoIndex>& clusterOf,
                 std::size_t count,
                 Clusters& clusters)
{
    clusters.start.assign(1, 0);
    std::vector<std::size_t> size(count, 0);
    for (const GeoIndex c : clusterOf) {
        if (c >= 0) {
            ++size[std::size_t(c)];
        }
    }
    std::vector<std::size_t> fill(count);
    for (std::size_t c = 0; c < count; ++c) {
        fill[c] = clusters.start.back();
        clusters.start.push_back(clusters.start.back() + size[c]);
    }
    clusters.members.resize(clusters.start.back());
    for (std::size_t i = 0; i < clusterOf.size(); ++i) {
        if (clusterOf[i] >= 0) {
            clusters.members[fill[std::size_t(clusterOf[i])]++] = GeoIndex(i);
        }
    }
}

struct GridCell {
    std::array<std::int64_t, 3> key {};
    std::array<double, 3> position {};
    bool snaps = false;
};

// Every snapped point of the Group joins the cluster of its grid position, alone or not.
void
buildGridClusters(const GeoFuseParams& params,
                  const std::vector<std::array<double, 3>>& positions,
                  const GeoElementMask& snapMask,
                  const std::vector<std::size_t>& offsets,
                  Clusters& clusters,
                  std::vector<std::array<double, 3>>& clusterPositions)
{
    const std::size_t n = positions.size();
    std::array<double, 3> origin = { 0., 0., 0. };
    std::array<double, 3> spacing = params.gridSpacing;
    if (params.gridType != eGeoFuseGridSpacing) {
        std::array<double, 3> lo = positions[0];
        std::array<double, 3> hi = positions[0];
        for (const std::array<double, 3>& p : positions) {
            for (std::size_t a = 0; a < 3; ++a) {
                lo[a] = std::min(lo[a], p[a]);
                hi[a] = std::max(hi[a], p[a]);
            }
        }
        for (std::size_t a = 0; a < 3; ++a) {
            const int power = std::clamp(params.gridPower2[a], 0, 30);
            const double lines = params.gridType == eGeoFuseGridLines ? double(std::max(params.gridLines[a], 2)) : double(std::max(1 << power, 2));
            origin[a] = lo[a];
            spacing[a] = (hi[a] - lo[a]) / (lines - 1.);
        }
    }
    for (std::size_t a = 0; a < 3; ++a) {
        origin[a] += params.gridOffset[a];
    }
    const double tolerance = std::max(params.gridTolerance, 0.) / 100.;

    std::vector<GridCell> cells(n);
    geoParallelFor(n, [&](std::size_t i) {
        if (!snapMask[offsets[i]]) {
            return;
        }
        GridCell& cell = cells[i];
        cell.snaps = true;
        for (std::size_t a = 0; a < 3; ++a) {
            const double x = positions[i][a];
            const double s = spacing[a];
            if (!(s > 0.) || !std::isfinite(s)) {
                cell.key[a] = std::bit_cast<std::int64_t>(x);
                cell.position[a] = x;
                continue;
            }
            const double q = (x - origin[a]) / s;
            double r = std::floor(q + 0.5);
            if (params.gridRounding == eGeoFuseGridRoundDown) {
                r = std::floor(q);
            } else if (params.gridRounding == eGeoFuseGridRoundUp) {
                r = std::ceil(q);
            }
            if (!(std::abs(r) < 1e15)) {
                cell.snaps = false;
                return;
            }
            cell.key[a] = std::int64_t(r);
            cell.position[a] = origin[a] + r * s;
            if (std::abs(x - cell.position[a]) > tolerance * s * (1. + 1e-9)) {
                cell.snaps = false;
                return;
            }
        }
    });

    std::map<std::array<std::int64_t, 3>, GeoIndex> ids;
    std::vector<GeoIndex> clusterOf(n, -1);
    for (std::size_t i = 0; i < n; ++i) {
        if (!cells[i].snaps) {
            continue;
        }
        const auto inserted = ids.emplace(cells[i].key, GeoIndex(clusterPositions.size()));
        if (inserted.second) {
            clusterPositions.push_back(cells[i].position);
        }
        clusterOf[i] = inserted.first->second;
    }
    compressClusters(clusterOf, clusterPositions.size(), clusters);
    for (std::size_t c = 0; c < clusterPositions.size(); ++c) {
        clusters.dest.push_back(clusters.members[clusters.start[c]]);
    }
    clusters.target = clusters.dest;
}

// Each snapping point follows its attribute to the point it names, and on until a point that
// does not snap; a loop ends at its lowest-numbered point. The points that meet at one end
// form a cluster and take that end's position.
void
buildSpecifiedClusters(const GeoAttribute& snapTo,
                       const std::vector<std::array<double, 3>>& positions,
                       const GeoElementMask& snapMask,
                       const std::vector<std::size_t>& offsets,
                       Clusters& clusters,
                       std::vector<std::array<double, 3>>& clusterPositions)
{
    const std::size_t n = positions.size();
    std::vector<GeoIndex> next(n, -1);
    for (std::size_t i = 0; i < n; ++i) {
        if (!snapMask[offsets[i]]) {
            continue;
        }
        const double v = numericComponent(snapTo, offsets[i], 0);
        if (v >= 0. && v < double(n) && std::size_t(v) != i) {
            next[i] = GeoIndex(v);
        }
    }

    std::vector<GeoIndex> root(n, -1);
    std::vector<char> state(n, 0);
    std::vector<GeoIndex> path;
    for (std::size_t i = 0; i < n; ++i) {
        if (state[i] == 2) {
            continue;
        }
        path.clear();
        GeoIndex current = GeoIndex(i);
        GeoIndex resolved = -1;
        for (;;) {
            const std::size_t c = std::size_t(current);
            if (state[c] == 2) {
                resolved = root[c];
                break;
            }
            if (state[c] == 1) {
                resolved = current;
                for (GeoIndex j = next[c]; j != current; j = next[std::size_t(j)]) {
                    resolved = std::min(resolved, j);
                }
                break;
            }
            state[c] = 1;
            path.push_back(current);
            if (next[c] < 0) {
                resolved = current;
                break;
            }
            current = next[c];
        }
        for (const GeoIndex p : path) {
            root[std::size_t(p)] = resolved;
            state[std::size_t(p)] = 2;
        }
    }

    std::vector<std::size_t> size(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        ++size[std::size_t(root[i])];
    }
    std::vector<GeoIndex> clusterOfRoot(n, -1);
    std::vector<GeoIndex> clusterOf(n, -1);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t r = std::size_t(root[i]);
        if (size[r] < 2) {
            continue;
        }
        if (clusterOfRoot[r] < 0) {
            clusterOfRoot[r] = GeoIndex(clusterPositions.size());
            clusterPositions.push_back(positions[r]);
            clusters.dest.push_back(GeoIndex(r));
        }
        clusterOf[i] = clusterOfRoot[r];
    }
    compressClusters(clusterOf, clusterPositions.size(), clusters);
    clusters.target = clusters.dest;
}

/**
 * @brief Writes each cluster's reduced attribute values to its members. With @p writable set,
 * only members it marks take the value, matching which points had their positions moved; every
 * cluster holds at least one writable member, the snapped point that formed it.
 **/
bool
snapAttributes(GeoDetailBuilder& builder,
               const GeoDetail& input,
               const std::vector<std::size_t>& offsets,
               const Clusters& clusters,
               const std::vector<char>* writable,
               const GeoFuseParams& params,
               std::string* error,
               std::vector<std::string>* warnings)
{
    const auto fail = [&](const std::string& why) {
        if (error) {
            *error = why;
        }

        return false;
    };

    const auto canWrite = [&](GeoIndex m) {
        return !writable || (*writable)[std::size_t(m)];
    };
    std::vector<char> clustered(offsets.size(), 0);
    for (const GeoIndex m : clusters.members) {
        clustered[std::size_t(m)] = canWrite(m) ? 1 : 0;
    }
    std::vector<std::size_t> sources;
    std::vector<double> weights;
    for (const GeoFuseAttributeSnap& entry : params.attributesToSnap) {
        const GeoReduceMethodEnum method = GeoFuse::outputMethod(entry.outputValues);
        const GeoAttribute* weight = nullptr;
        if (geoReduceUsesWeights(method)) {
            weight = input.findAttribute(eGeoAttribClassPoint, entry.weightAttribute);
            if (!weight) {
                return fail("The weight attribute '" + entry.weightAttribute + "' is not a point attribute.");
            }
            if (!isNumeric(weight->storage()) || weight->isArray()) {
                return fail("The weight attribute '" + entry.weightAttribute + "' must be a number.");
            }
        }
        std::vector<std::string> names;
        for (std::size_t i = 0; i < input.attributeCount(eGeoAttribClassPoint); ++i) {
            const std::string& name = input.attribute(eGeoAttribClassPoint, i).name();
            if (name != params.positionAttribute && name != GeoDetail::kPositionName && geoNameMatchesPattern(entry.pointAttributes, name)) {
                names.push_back(name);
            }
        }
        for (const std::string& name : names) {
            const GeoAttribute* src = input.findAttribute(eGeoAttribClassPoint, name);
            std::string why;
            const std::optional<GeoAttributeDesc> desc = geoReduceDesc(src->desc(), method, &why);
            if (!desc) {
                if (warnings) {
                    warnings->push_back("Attributes To Snap: '" + name + "' was skipped: " + why);
                }
                continue;
            }
            const bool inPlace = *desc == src->desc();
            GeoAttribute* dst = inPlace ? builder.attributeForWriting(eGeoAttribClassPoint, name) : &builder.addAttribute(eGeoAttribClassPoint, *desc);
            const auto reduce = [&](std::span<const GeoIndex> members, std::size_t to) {
                sources.clear();
                weights.clear();
                for (const GeoIndex m : members) {
                    sources.push_back(offsets[std::size_t(m)]);
                    if (weight) {
                        weights.push_back(numericComponent(*weight, offsets[std::size_t(m)], 0));
                    }
                }
                std::size_t winner = kGeoReduceNoWinner;

                return geoReduceInto(*src, sources, weights, method, *dst, to, &winner, error);
            };
            if (!inPlace) {
                for (std::size_t i = 0; i < offsets.size(); ++i) {
                    const GeoIndex self = GeoIndex(i);
                    if (!clustered[i] && !reduce(std::span<const GeoIndex>(&self, 1), offsets[i])) {
                        return false;
                    }
                }
            }
            for (std::size_t c = 0; c < clusters.count(); ++c) {
                const std::span<const GeoIndex> members = clusters.of(c);
                GeoIndex slot = clusters.dest[c];
                if (!canWrite(slot)) {
                    const auto first = std::find_if(members.begin(), members.end(), canWrite);
                    if (first == members.end()) {
                        continue;
                    }
                    slot = *first;
                }
                const std::size_t destination = offsets[std::size_t(slot)];
                if (!reduce(members, destination)) {
                    return false;
                }
                for (const GeoIndex m : members) {
                    if (m != slot && canWrite(m)) {
                        dst->copyElement(offsets[std::size_t(m)], destination);
                    }
                }
            }
        }
    }

    return true;
}

void
snapGroups(GeoDetailBuilder& builder,
           const GeoDetail& input,
           const std::vector<std::size_t>& offsets,
           const Clusters& clusters,
           const std::vector<char>* writable,
           const GeoFuseParams& params)
{
    for (const GeoFuseGroupSnap& entry : params.groupsToSnap) {
        for (const std::string& name : input.groupNames(eGeoAttribClassPoint)) {
            if (!geoNameMatchesPattern(entry.pointGroupNames, name)) {
                continue;
            }
            const GeoElementGroup* source = input.findGroup(eGeoAttribClassPoint, name);
            GeoElementGroup* group = builder.groupForWriting(eGeoAttribClassPoint, name);
            if (!source || !group) {
                continue;
            }
            for (std::size_t c = 0; c < clusters.count(); ++c) {
                const std::span<const GeoIndex> members = clusters.of(c);
                std::size_t inGroup = 0;
                for (const GeoIndex m : members) {
                    inGroup += source->contains(GeoOffset(offsets[std::size_t(m)])) ? 1 : 0;
                }
                bool result = false;
                switch (entry.propagation) {
                case eGeoFuseGroupUnion:
                    result = inGroup > 0;
                    break;
                case eGeoFuseGroupLeastPointNumber:
                    result = source->contains(GeoOffset(offsets[std::size_t(members.front())]));
                    break;
                case eGeoFuseGroupGreatestPointNumber:
                    result = source->contains(GeoOffset(offsets[std::size_t(members.back())]));
                    break;
                case eGeoFuseGroupIntersect:
                    result = inGroup == members.size();
                    break;
                case eGeoFuseGroupMostCommon:
                    result = 2 * inGroup >= members.size();
                    break;
                }
                for (const GeoIndex m : members) {
                    if (!writable || (*writable)[std::size_t(m)]) {
                        group->set(GeoOffset(offsets[std::size_t(m)]), result);
                    }
                }
            }
        }
    }
}
} // anonymous namespace

GeoReduceMethodEnum
GeoFuse::outputMethod(int choice)
{
    return kOutputMethods[std::clamp(choice, 0, kGeoFuseOutputValueCount - 1)];
}

const char*
GeoFuse::outputMethodLabel(int choice)
{
    return choice >= 0 && choice < kGeoFuseOutputValueCount ? kOutputLabels[choice] : "";
}

bool
GeoFuse::fusePoints(GeoDetailBuilder& builder,
                    const GeoDetail* target,
                    const GeoFuseParams& params,
                    std::string* error,
                    std::vector<std::string>* warnings)
{
    const auto fail = [&](const std::string& why) {
        if (error) {
            *error = why;
        }

        return false;
    };

    const GeoDetail input = builder.detail();
    const std::vector<std::size_t> offsets = geoLiveOffsets(input.pointMap());
    const std::size_t n = offsets.size();
    if (n == 0) {
        return true;
    }
    const bool nearMode = params.snapTo == eGeoFuseSnapToNearPoints;
    const bool sameGeometry = target == nullptr || !nearMode;
    const GeoDetail& targetDetail = sameGeometry ? input : *target;

    const GeoAttribute* position = input.findAttribute(eGeoAttribClassPoint, params.positionAttribute);
    if (!position) {
        return fail("The position attribute '" + params.positionAttribute + "' is not a point attribute.");
    }
    if (!isFloatTuple3(*position)) {
        return fail("The position attribute '" + params.positionAttribute + "' must be a float vector of three components.");
    }
    const GeoAttribute* targetPosition = sameGeometry ? position : target->findAttribute(eGeoAttribClassPoint, params.positionAttribute);
    if (!targetPosition) {
        return fail("The position attribute '" + params.positionAttribute + "' is not a point attribute of the target geometry.");
    }
    if (!isFloatTuple3(*targetPosition)) {
        return fail("The target geometry's '" + params.positionAttribute + "' must be a float vector of three components.");
    }

    GeoElementMask snapMask;
    if (!geoSelectElements(input, eGeoAttribClassPoint, params.group, &snapMask, error)) {
        return false;
    }
    std::vector<std::array<double, 3>> positions(n);
    for (std::size_t i = 0; i < n; ++i) {
        positions[i] = tuple3(*position, offsets[i]);
    }
    std::vector<std::array<double, 3>> targetPositions;
    std::vector<char> isTarget;
    Clusters clusters;
    std::vector<std::array<double, 3>> clusterPositions;
    if (!nearMode) {
        if (params.snapTo == eGeoFuseSnapToGrid) {
            buildGridClusters(params, positions, snapMask, offsets, clusters, clusterPositions);
        } else {
            const GeoAttribute* snapTo = input.findAttribute(eGeoAttribClassPoint, params.targetPointsAttribute);
            if (!snapTo) {
                return fail("The target points attribute '" + params.targetPointsAttribute + "' is not a point attribute.");
            }
            if (!isNumeric(snapTo->storage()) || snapTo->storage() == eGeoStorageFloat32 || snapTo->storage() == eGeoStorageFloat64 || snapTo->isArray() || snapTo->tupleSize() != 1) {
                return fail("The target points attribute '" + params.targetPointsAttribute + "' must be an integer.");
            }
            buildSpecifiedClusters(*snapTo, positions, snapMask, offsets, clusters, clusterPositions);
        }
    }
    if (nearMode) {
        GeoElementMask targetMask;
        if (params.useTargetGroup) {
            if (!geoSelectElements(targetDetail, eGeoAttribClassPoint, params.targetGroup, &targetMask, error)) {
                return false;
            }
        } else if (sameGeometry) {
            targetMask = snapMask;
        } else if (!geoSelectElements(targetDetail, eGeoAttribClassPoint, "", &targetMask, error)) {
            return false;
        }

        const std::vector<std::size_t> targetOffsets = sameGeometry ? offsets : geoLiveOffsets(targetDetail.pointMap());
        const std::size_t targetCount = targetOffsets.size();
        if (!sameGeometry) {
            targetPositions.resize(targetCount);
            for (std::size_t k = 0; k < targetCount; ++k) {
                targetPositions[k] = tuple3(*targetPosition, targetOffsets[k]);
            }
        }
        const std::vector<std::array<double, 3>>& treePositions = sameGeometry ? positions : targetPositions;
        isTarget.assign(targetCount, 0);
        bool everyPointIsTarget = true;
        for (std::size_t k = 0; k < targetCount; ++k) {
            isTarget[k] = targetMask[targetOffsets[k]];
            everyPointIsTarget = everyPointIsTarget && isTarget[k];
        }

        std::shared_ptr<const GeoPointTree> tree;
        if (everyPointIsTarget && params.positionAttribute == GeoDetail::kPositionName) {
            tree = targetDetail.pointTree();
        } else {
            std::vector<std::array<double, 3>> treePoints;
            std::vector<GeoIndex> treeIndices;
            for (std::size_t k = 0; k < targetCount; ++k) {
                if (isTarget[k]) {
                    treePoints.push_back(treePositions[k]);
                    treeIndices.push_back(GeoIndex(k));
                }
            }
            tree = std::make_shared<GeoPointTree>(std::span<const std::array<double, 3>>(treePoints), std::span<const GeoIndex>(treeIndices));
        }

        const GeoAttribute* radius = nullptr;
        if (params.useRadiusAttribute) {
            radius = input.findAttribute(eGeoAttribClassPoint, params.radiusAttribute);
            if (!radius) {
                return fail("The radius attribute '" + params.radiusAttribute + "' is not a point attribute.");
            }
            if (!isNumeric(radius->storage()) || radius->isArray()) {
                return fail("The radius attribute '" + params.radiusAttribute + "' must be a number.");
            }
        }

        const GeoAttribute* match = nullptr;
        const GeoAttribute* targetMatch = nullptr;
        if (params.useMatchAttribute) {
            match = input.findAttribute(eGeoAttribClassPoint, params.matchAttribute);
            targetMatch = sameGeometry ? match : target->findAttribute(eGeoAttribClassPoint, params.matchAttribute);
            if (!match || !targetMatch) {
                return fail("The match attribute '" + params.matchAttribute + "' is not a point attribute" + (match ? " of the target geometry." : "."));
            }
            const auto supported = [](const GeoAttribute& a) {
                return !a.isArray() && (isNumeric(a.storage()) || a.storage() == eGeoStorageString);
            };
            if (!supported(*match) || !supported(*targetMatch)) {
                return fail("The match attribute '" + params.matchAttribute + "' must be a number, a vector or a string.");
            }
            if ((match->storage() == eGeoStorageString) != (targetMatch->storage() == eGeoStorageString) || match->tupleSize() != targetMatch->tupleSize()) {
                return fail("The match attribute '" + params.matchAttribute + "' differs in type between the two geometries.");
            }
        }
        const auto matches = [&](std::size_t i, std::size_t k) {
            const std::size_t a = offsets[i];
            const std::size_t b = targetOffsets[k];
            bool equal = true;
            for (int c = 0; c < match->tupleSize() && equal; ++c) {
                if (match->storage() == eGeoStorageString) {
                    equal = match->getString(a, c) == targetMatch->getString(b, c);
                } else {
                    equal = std::abs(numericComponent(*match, a, c) - numericComponent(*targetMatch, b, c)) <= params.matchTolerance;
                }
            }

            return params.matchCondition == eGeoFuseMatchEqual ? equal : !equal;
        };

        const bool closest = params.snapUsing == eGeoFuseUsingClosestTargetPoint;
        std::vector<GeoIndex> snapsTo(n, -1);
        geoParallelFor(n, [&](std::size_t i) {
            if (!snapMask[offsets[i]]) {
                return;
            }
            const double distance = radius ? numericComponent(*radius, offsets[i], 0) : params.snapDistance;
            if (!(distance >= 0.)) {
                return;
            }
            thread_local std::vector<GeoIndex> found;
            tree->within(positions[i], distance, 0, found);
            GeoIndex best = -1;
            for (const GeoIndex k : found) {
                if (sameGeometry && k == GeoIndex(i)) {
                    continue;
                }
                if (match && !matches(i, std::size_t(k))) {
                    continue;
                }
                if (closest) {
                    best = k;
                    break;
                }
                if (best < 0 || k < best) {
                    best = k;
                }
            }
            // A target point that is already the least target within reach is where others gather.
            if (!closest && sameGeometry && best > GeoIndex(i) && isTarget[i]) {
                best = -1;
            }
            snapsTo[i] = best;
        });

        std::vector<GeoIndex> clusterOf(n, -1);
        if (sameGeometry) {
            GeoDisjointSets<GeoIndex> sets(n);
            for (std::size_t i = 0; i < n; ++i) {
                if (snapsTo[i] < 0) {
                    continue;
                }
                sets.unite(GeoIndex(i), snapsTo[i]);
            }
            std::vector<std::size_t> size(n, 0);
            for (std::size_t i = 0; i < n; ++i) {
                ++size[std::size_t(sets.find(GeoIndex(i)))];
            }
            std::vector<GeoIndex> clusterOfRoot(n, -1);
            std::vector<std::size_t> fill;
            for (std::size_t i = 0; i < n; ++i) {
                const std::size_t root = std::size_t(sets.find(GeoIndex(i)));
                if (size[root] < 2) {
                    continue;
                }
                if (clusterOfRoot[root] < 0) {
                    clusterOfRoot[root] = GeoIndex(clusters.count());
                    clusters.dest.push_back(-1);
                    clusters.start.push_back(clusters.start.back() + size[root]);
                    fill.push_back(clusters.start[clusters.start.size() - 2]);
                }
                clusterOf[i] = clusterOfRoot[root];
            }
            clusters.members.resize(clusters.start.back());
            for (std::size_t i = 0; i < n; ++i) {
                const GeoIndex c = clusterOf[i];
                if (c < 0) {
                    continue;
                }
                clusters.members[fill[std::size_t(c)]++] = GeoIndex(i);
                if (clusters.dest[std::size_t(c)] < 0 && isTarget[i]) {
                    clusters.dest[std::size_t(c)] = GeoIndex(i);
                }
            }
            clusters.target = clusters.dest;
        } else {
            std::vector<GeoIndex> clusterOfTarget(targetCount, -1);
            std::vector<std::size_t> size;
            for (std::size_t i = 0; i < n; ++i) {
                const GeoIndex k = snapsTo[i];
                if (k < 0) {
                    continue;
                }
                GeoIndex& c = clusterOfTarget[std::size_t(k)];
                if (c < 0) {
                    c = GeoIndex(clusters.count());
                    clusters.dest.push_back(GeoIndex(i));
                    clusters.target.push_back(k);
                    size.push_back(0);
                }
                ++size[std::size_t(c)];
                clusterOf[i] = c;
            }
            std::vector<std::size_t> fill(size.size());
            for (std::size_t c = 0; c < size.size(); ++c) {
                fill[c] = clusters.start.back();
                clusters.start.push_back(clusters.start.back() + size[c]);
            }
            clusters.members.resize(clusters.start.back());
            for (std::size_t i = 0; i < n; ++i) {
                if (clusterOf[i] >= 0) {
                    clusters.members[fill[std::size_t(clusterOf[i])]++] = GeoIndex(i);
                }
            }
        }
    }
    const std::size_t clusterCount = clusters.count();

    if (!nearMode) {
        if (clusterCount > 0) {
            GeoAttribute& out = params.positionAttribute == GeoDetail::kPositionName ? builder.positionForWriting()
                                                                                     : *builder.attributeForWriting(eGeoAttribClassPoint, params.positionAttribute);
            for (std::size_t c = 0; c < clusterCount; ++c) {
                for (const GeoIndex m : clusters.of(c)) {
                    setTuple3(out, offsets[std::size_t(m)], clusterPositions[c]);
                }
            }
        }
    } else if (sameGeometry) {
        const GeoReduceMethodEnum method = outputMethod(std::clamp(params.outputPositions, 0, kGeoFuseOutputPositionCount - 1));
        const GeoAttribute* weight = nullptr;
        if (geoReduceUsesWeights(method)) {
            weight = input.findAttribute(eGeoAttribClassPoint, params.weightAttribute);
            if (!weight) {
                return fail("The weight attribute '" + params.weightAttribute + "' is not a point attribute.");
            }
            if (!isNumeric(weight->storage()) || weight->isArray()) {
                return fail("The weight attribute '" + params.weightAttribute + "' must be a number.");
            }
        }
        const std::optional<GeoAttributeDesc> desc = geoReduceDesc(position->desc(), method, error);
        if (!desc) {
            return false;
        }
        GeoAttribute reduced(*desc, clusterCount);
        std::vector<std::size_t> sources;
        std::vector<double> weights;
        for (std::size_t c = 0; c < clusterCount; ++c) {
            sources.clear();
            weights.clear();
            for (const GeoIndex m : clusters.of(c)) {
                sources.push_back(offsets[std::size_t(m)]);
                if (weight) {
                    weights.push_back(numericComponent(*weight, offsets[std::size_t(m)], 0));
                }
            }
            std::size_t winner = kGeoReduceNoWinner;
            if (!geoReduceInto(*position, sources, weights, method, reduced, c, &winner, error)) {
                return false;
            }
        }
        if (clusterCount > 0) {
            GeoAttribute& out = params.positionAttribute == GeoDetail::kPositionName ? builder.positionForWriting()
                                                                                     : *builder.attributeForWriting(eGeoAttribClassPoint, params.positionAttribute);
            for (std::size_t c = 0; c < clusterCount; ++c) {
                const std::array<double, 3> value = tuple3(reduced, c);
                for (const GeoIndex m : clusters.of(c)) {
                    const std::size_t offset = offsets[std::size_t(m)];
                    if (snapMask[offset] || (params.modifyTarget && isTarget[std::size_t(m)])) {
                        setTuple3(out, offset, value);
                    }
                }
            }
        }
    } else if (clusterCount > 0) {
        GeoAttribute& out = params.positionAttribute == GeoDetail::kPositionName ? builder.positionForWriting()
                                                                                 : *builder.attributeForWriting(eGeoAttribClassPoint, params.positionAttribute);
        for (std::size_t c = 0; c < clusterCount; ++c) {
            const std::array<double, 3>& value = targetPositions[std::size_t(clusters.target[c])];
            for (const GeoIndex m : clusters.of(c)) {
                setTuple3(out, offsets[std::size_t(m)], value);
            }
        }
    }

    std::vector<char> writable;
    if (nearMode && sameGeometry && !params.modifyTarget) {
        writable.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            writable[i] = snapMask[offsets[i]];
        }
    }
    if (clusterCount > 0 && !snapAttributes(builder, input, offsets, clusters, writable.empty() ? nullptr : &writable, params, error, warnings)) {
        return false;
    }
    if (clusterCount > 0) {
        snapGroups(builder, input, offsets, clusters, writable.empty() ? nullptr : &writable, params);
    }

    if (params.fuseSnappedPoints && clusterCount > 0) {
        const std::shared_ptr<const GeoReverseTopology> reverse = input.reverseTopology();
        std::vector<GeoOffset> fused;
        std::vector<GeoOffset> touched;
        for (std::size_t c = 0; c < clusterCount; ++c) {
            const GeoOffset destination = GeoOffset(offsets[std::size_t(clusters.dest[c])]);
            for (const GeoIndex m : clusters.of(c)) {
                if (m == clusters.dest[c]) {
                    continue;
                }
                const GeoOffset point = GeoOffset(offsets[std::size_t(m)]);
                for (const GeoOffset v : reverse->pointVertices(point)) {
                    builder.setVertexPoint(v, destination);
                    touched.push_back(input.vertexPrimitive(v));
                }
                fused.push_back(point);
            }
        }
        if (!params.keepFusedPoints) {
            builder.deletePoints(fused, eGeoPointDeleteKeepReferenced);
        }

        if (params.removeDegenerate && !touched.empty()) {
            geoSortUnique(touched);
            std::vector<GeoOffset> degenerate;
            std::vector<GeoOffset> repeated;
            {
                const GeoDetail& d = builder.detail();
                std::vector<GeoOffset> kept;
                std::vector<GeoOffset> dropped;
                std::vector<GeoOffset> distinct;
                for (const GeoOffset prim : touched) {
                    if (!d.primitiveMap().isLive(prim)) {
                        continue;
                    }
                    const GeoPrimitiveTypeEnum type = d.primitiveType(prim);
                    if (type != eGeoPrimitivePolygon && type != eGeoPrimitivePolyline) {
                        continue;
                    }
                    const GeoVertexRange range = d.primitiveVertices(prim);
                    kept.clear();
                    dropped.clear();
                    for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
                        if (!kept.empty() && d.vertexPoint(v) == d.vertexPoint(kept.back())) {
                            dropped.push_back(v);
                        } else {
                            kept.push_back(v);
                        }
                    }
                    while (type == eGeoPrimitivePolygon && kept.size() > 1 && d.vertexPoint(kept.back()) == d.vertexPoint(kept.front())) {
                        dropped.push_back(kept.back());
                        kept.pop_back();
                    }
                    distinct.clear();
                    for (const GeoOffset v : kept) {
                        distinct.push_back(d.vertexPoint(v));
                    }
                    geoSortUnique(distinct);
                    if (GeoOffset(distinct.size()) < geoPrimitiveMinVertexCount(type)) {
                        degenerate.push_back(prim);
                    } else {
                        repeated.insert(repeated.end(), dropped.begin(), dropped.end());
                    }
                }
            }
            if (!degenerate.empty()) {
                builder.deletePrimitives(degenerate, params.removeDegenerateUnusedPoints);
            }
            if (!repeated.empty()) {
                // Deleting a point removes the vertices using it and keeps each primitive's
                // remaining vertices in order, which is what dropping a repeated vertex needs.
                const GeoOffset scratch = builder.appendPoints(1);
                for (const GeoOffset v : repeated) {
                    builder.setVertexPoint(v, scratch);
                }
                builder.deletePoints(std::span<const GeoOffset>(&scratch, 1), eGeoPointDeleteDegenerate);
            }
        }
    }

    if (params.removeAllUnusedPoints) {
        std::vector<GeoOffset> all;
        for (const std::size_t offset : geoLiveOffsets(builder.detail().pointMap())) {
            all.push_back(GeoOffset(offset));
        }
        builder.deletePoints(all, eGeoPointDeleteKeepReferenced);
    }

    if (params.recomputeNormals && clusterCount > 0) {
        const GeoDetail& d = builder.detail();
        const bool pointN = d.findAttribute(eGeoAttribClassPoint, "N") != nullptr;
        const bool vertexN = d.findAttribute(eGeoAttribClassVertex, "N") != nullptr;
        if (pointN || vertexN) {
            const std::shared_ptr<const GeoReverseTopology> reverse = d.reverseTopology();
            std::vector<GeoOffset> affectedPoints;
            std::vector<GeoOffset> affectedPrims;
            for (const GeoIndex m : clusters.members) {
                const GeoOffset point = GeoOffset(offsets[std::size_t(m)]);
                if (!d.pointMap().isLive(point)) {
                    continue;
                }
                affectedPoints.push_back(point);
                for (const GeoOffset v : reverse->pointVertices(point)) {
                    affectedPrims.push_back(d.vertexPrimitive(v));
                }
            }
            geoSortUnique(affectedPrims);
            std::vector<GeoOffset> affectedVertices;
            for (const GeoOffset prim : affectedPrims) {
                const GeoVertexRange range = d.primitiveVertices(prim);
                for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
                    affectedVertices.push_back(v);
                    affectedPoints.push_back(d.vertexPoint(v));
                }
            }
            geoSortUnique(affectedPoints);
            if (pointN) {
                recomputeNormals(builder, eGeoAttribClassPoint, affectedPoints, warnings);
            }
            if (vertexN) {
                recomputeNormals(builder, eGeoAttribClassVertex, affectedVertices, warnings);
            }
        }
    }

    if (params.useSnappedPointsGroup) {
        if (!geoIsValidAttribName(params.snappedPointsGroup)) {
            return fail("'" + params.snappedPointsGroup + "' is not a valid group name.");
        }
        builder.removeGroup(eGeoAttribClassPoint, params.snappedPointsGroup);
        GeoElementGroup& group = builder.addGroup(eGeoAttribClassPoint, params.snappedPointsGroup);
        const GeoIndexMap& points = builder.detail().pointMap();
        for (const GeoIndex m : clusters.members) {
            const GeoOffset point = GeoOffset(offsets[std::size_t(m)]);
            if (points.isLive(point)) {
                group.add(point);
            }
        }
    }

    if (params.useSnappedDestinationAttribute) {
        if (!geoIsValidAttribName(params.snappedDestinationAttribute) || params.snappedDestinationAttribute == GeoDetail::kPositionName) {
            return fail("'" + params.snappedDestinationAttribute + "' is not a valid attribute name.");
        }
        builder.removeAttribute(eGeoAttribClassPoint, params.snappedDestinationAttribute);
        GeoAttributeDesc desc;
        desc.name = params.snappedDestinationAttribute;
        desc.storage = eGeoStorageInt32;
        GeoAttribute& out = builder.addAttribute(eGeoAttribClassPoint, desc);
        const std::int32_t none = -1;
        out.fill<std::int32_t>(0, out.size(), std::span<const std::int32_t>(&none, 1));
        const GeoIndexMap& points = builder.detail().pointMap();
        for (std::size_t c = 0; c < clusterCount; ++c) {
            std::int32_t destination = std::int32_t(clusters.target[c]);
            if (sameGeometry) {
                const GeoOffset d = GeoOffset(offsets[std::size_t(clusters.dest[c])]);
                destination = points.isLive(d) ? std::int32_t(points.indexFromOffset(d)) : -1;
            }
            for (const GeoIndex m : clusters.of(c)) {
                const GeoOffset point = GeoOffset(offsets[std::size_t(m)]);
                if (points.isLive(point)) {
                    out.set<std::int32_t>(std::size_t(point), destination);
                }
            }
        }
    }

    return true;
}

GeoFuse::GeoFuse(NodePtr node)
    : NativeEffectBase(node)
    , _attributesToSnap(attributeSnapSpec())
    , _groupsToSnap(groupSnapSpec())
{
}

GeoFuse::~GeoFuse()
{
}

const NodeSpec*
GeoFuse::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

namespace {

ChoiceOption
option(const char* id,
       const QString& label,
       const QString& hint = QString())
{
    return ChoiceOption(id, label.toStdString(), hint.toStdString());
}

std::vector<ChoiceOption>
outputOptions(int count)
{
    std::vector<ChoiceOption> options;
    for (int i = 0; i < count; ++i) {
        options.push_back(ChoiceOption(kOutputIds[i], kOutputLabels[i], ""));
    }

    return options;
}
} // anonymous namespace

RepeatedBlockSpec
GeoFuse::attributeSnapSpec()
{
    RepeatedBlockSpec spec;
    spec.countName = kGeoFuseParamAttributesToSnap;
    spec.countLabel = tr("Attributes To Snap").toStdString();
    spec.countHint = tr("How many sets of point attributes are combined over the points that snap together, each with its own method.").toStdString();
    spec.countDefault = 0;
    spec.countMinimum = 0;
    spec.countMaximum = 64;
    spec.groupStem = kGeoFuseParamAttributeSnapGroup;
    spec.groupLabel = tr("Attribute Snap").toStdString();
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;

    RepeatedKnobSpec values;
    values.type = RepeatedKnobSpec::Type::Choice;
    values.stem = kGeoFuseParamAttributeSnapOutputValues;
    values.label = tr("Output Values").toStdString();
    values.hint = tr("How the attributes' values over the points that snap together are combined.").toStdString();
    values.choices = outputOptions(kGeoFuseOutputValueCount);
    values.defaults = { 0. };
    values.animates = false;
    spec.knobs.push_back(values);

    RepeatedKnobSpec names;
    names.type = RepeatedKnobSpec::Type::String;
    names.stem = kGeoFuseParamAttributeSnapPointAttributes;
    names.label = tr("Point Attributes").toStdString();
    names.hint = tr("The point attributes to combine: names or globs separated by spaces, ^ removing what it matches.").toStdString();
    names.animates = false;
    spec.knobs.push_back(names);

    RepeatedKnobSpec weight;
    weight.type = RepeatedKnobSpec::Type::String;
    weight.stem = kGeoFuseParamAttributeSnapWeightAttribute;
    weight.label = tr("Weight Attribute").toStdString();
    weight.hint = tr("The numeric point attribute the weighted methods read.").toStdString();
    weight.defaultString = "weight";
    weight.animates = false;
    spec.knobs.push_back(weight);

    return spec;
}

RepeatedBlockSpec
GeoFuse::groupSnapSpec()
{
    RepeatedBlockSpec spec;
    spec.countName = kGeoFuseParamGroupsToSnap;
    spec.countLabel = tr("Groups To Snap").toStdString();
    spec.countHint = tr("How many sets of point groups decide the membership of the points that snap together, each with its own rule.").toStdString();
    spec.countDefault = 0;
    spec.countMinimum = 0;
    spec.countMaximum = 64;
    spec.groupStem = kGeoFuseParamGroupSnapGroup;
    spec.groupLabel = tr("Group Snap").toStdString();
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;

    RepeatedKnobSpec propagation;
    propagation.type = RepeatedKnobSpec::Type::Choice;
    propagation.stem = kGeoFuseParamGroupSnapPropagation;
    propagation.label = tr("Group Propagation").toStdString();
    propagation.hint = tr("Which points that snap together decide whether the result is in the group.").toStdString();
    propagation.choices = { option("union", tr("Union"), tr("In the group when any of them is.")),
                            option("leastPointNumber", tr("Least Point Number"), tr("As the lowest-numbered of them.")),
                            option("greatestPointNumber", tr("Greatest Point Number"), tr("As the highest-numbered of them.")),
                            option("intersect", tr("Intersect"), tr("In the group when all of them are.")),
                            option("mostCommon", tr("Most Common"), tr("As most of them are.")) };
    propagation.defaults = { 0. };
    propagation.animates = false;
    spec.knobs.push_back(propagation);

    RepeatedKnobSpec names;
    names.type = RepeatedKnobSpec::Type::String;
    names.stem = kGeoFuseParamGroupSnapPointGroupNames;
    names.label = tr("Point Group Names").toStdString();
    names.hint = tr("The point groups: names or globs separated by spaces, ^ removing what it matches.").toStdString();
    names.animates = false;
    spec.knobs.push_back(names);

    return spec;
}

void
GeoFuse::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());
    GeoAttribOps::GeoOpsKnobParent parent = page;

    const auto addString = [&](const QString& label, const char* name, const QString& hint, const char* def) {
        KnobStringPtr k = createKnob<KnobString>(label.toStdString());
        k->setName(name);
        k->setHintToolTip(hint.toStdString());
        if (def && *def) {
            k->setDefaultValue(def);
        }
        k->setAnimationEnabled(false);
        parent.addKnob(k);

        return k;
    };
    const auto addBool = [&](const QString& label, const char* name, const QString& hint, bool def) {
        KnobBoolPtr k = createKnob<KnobBool>(label.toStdString());
        k->setName(name);
        k->setHintToolTip(hint.toStdString());
        k->setDefaultValue(def);
        k->setAnimationEnabled(false);
        parent.addKnob(k);

        return k;
    };
    const auto addChoice = [&](const QString& label, const char* name, const QString& hint, const std::vector<ChoiceOption>& options) {
        KnobChoicePtr k = createKnob<KnobChoice>(label.toStdString());
        k->setName(name);
        k->setHintToolTip(hint.toStdString());
        k->populateChoices(options);
        k->setDefaultValue(0);
        k->setAnimationEnabled(false);
        parent.addKnob(k);

        return k;
    };
    const auto addDouble = [&](const QString& label, const char* name, const QString& hint, int dimension, double def) {
        KnobDoublePtr k = createKnob<KnobDouble>(label.toStdString(), dimension);
        k->setName(name);
        k->setHintToolTip(hint.toStdString());
        for (int d = 0; d < dimension; ++d) {
            k->setDefaultValue(def, d);
        }
        parent.addKnob(k);

        return k;
    };
    const auto addInt = [&](const QString& label, const char* name, const QString& hint, int dimension, int def) {
        KnobIntPtr k = createKnob<KnobInt>(label.toStdString(), dimension);
        k->setName(name);
        k->setHintToolTip(hint.toStdString());
        for (int d = 0; d < dimension; ++d) {
            k->setDefaultValue(def, d);
        }
        parent.addKnob(k);

        return k;
    };

    _group = addString(tr("Group"), kGeoFuseParamGroup,
                       tr("The points that snap, as a point group pattern: numbers and ranges (0-10, 0-20:2), group names, "
                          "@attribute comparisons, ^ to remove from the selection and ! to invert a term. Empty for every point."),
                       "");
    _useTargetGroup = addBool(tr("Use Target Group"), kGeoFuseParamUseTargetGroup,
                              tr("Limits the points snapped to. Off, the points of the Group snap to each other, or to every point of the target geometry."),
                              false);
    _targetGroup = addString(tr("Target Group"), kGeoFuseParamTargetGroup,
                             tr("The points snapped to, as a point group pattern over the target geometry when one is connected, "
                                "over the Source otherwise. Empty for every point."),
                             "");
    _modifyTarget = addBool(tr("Modify Target"), kGeoFuseParamModifyTarget,
                            tr("Gives the target points outside the Group the combined position, snapped attributes and snapped groups too. "
                               "Ignored with a target geometry, which is never changed."),
                            false);

    GeoAttribOps::geoOpsAddSeparator(this, page, "snapToSeparator");
    _positionAttribute = addString(tr("Position Attribute"), kGeoFuseParamPositionAttribute,
                                   tr("The point attribute, a float vector of three components, that distances are measured with and "
                                      "that snapping moves."),
                                   "P");
    _snapTo = addChoice(tr("Snap To"), kGeoFuseParamSnapTo, tr("What the points snap to."),
                        { option("nearPoints", tr("Near Points"), tr("Target points within the snap distance.")),
                          option("grid", tr("Grid"), tr("The nearest point of a grid.")),
                          option("specifiedPoints", tr("Specified Points"), tr("The point an attribute names.")) });

    const KnobGroupPtr nearPointsGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Near Points"), "nearPoints", true);
    _nearPointsGroup = nearPointsGroup;
    parent = nearPointsGroup;
    KnobDoublePtr snapDistance = addDouble(tr("Snap Distance"), kGeoFuseParamSnapDistance,
                                           tr("How far a target point may be. 0 snaps only points at exactly the same position."), 1, 0.001);
    snapDistance->setMinimum(0.);
    snapDistance->setDisplayMaximum(1.);
    _snapDistance = snapDistance;

    _using = addChoice(tr("Using"), kGeoFuseParamUsing, tr("Which target point within reach a point snaps to."),
                       { option("leastTargetPointNumber", tr("Least Target Point Number"),
                                tr("The lowest-numbered one; the joins chain, so points within reach of each other in turn gather together.")),
                         option("closestTargetPoint", tr("Closest Target Point"), tr("The nearest one, the lower number on a tie.")) });
    GeoAttribOps::geoOpsAddSeparator(this, nearPointsGroup, "radiusSeparator");
    _useRadius = addBool(tr("Use Radius Attribute"), kGeoFuseParamUseRadiusAttribute,
                         tr("Reads each point's snap distance from a point attribute instead of Snap Distance."), false);
    _radius = addString(tr("Radius Attribute"), kGeoFuseParamRadiusAttribute,
                        tr("The numeric point attribute holding each snapping point's distance."), "pscale");
    GeoAttribOps::geoOpsAddSeparator(this, nearPointsGroup, "outputPositionsSeparator");
    _outputPositions = addChoice(tr("Output Positions"), kGeoFuseParamOutputPositions,
                                 tr("How the positions of the points that gather together are combined, per component, in point-number order."),
                                 outputOptions(kGeoFuseOutputPositionCount));
    _weightAttribute = addString(tr("Weight Attribute"), kGeoFuseParamWeightAttribute,
                                 tr("The numeric point attribute the weighted methods of Output Positions read."), "weight");

    const KnobGroupPtr gridGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Grid"), "grid", true);
    _gridGroup = gridGroup;
    parent = gridGroup;
    _gridType = addChoice(tr("Grid Type"), kGeoFuseParamGridType, tr("How the grid is laid out."),
                          { option("gridSpacing", tr("Grid Spacing"), tr("Lines this far apart on each axis.")),
                            option("gridLines", tr("Grid Lines"), tr("This many lines across the geometry's bounds on each axis.")),
                            option("powerOf2GridLines", tr("Power of 2 Grid Lines"), tr("Two to this power lines across the bounds on each axis.")) });
    _gridSpacing = addDouble(tr("Grid Spacing"), kGeoFuseParamGridSpacing, tr("The distance between grid lines on each axis."), 3, 0.1);
    _gridLines = addInt(tr("Grid Lines"), kGeoFuseParamGridLines, tr("The number of grid lines on each axis."), 3, 10);
    _gridPower2 = addInt(tr("Grid Power Two"), kGeoFuseParamGridPower2, tr("The power of two giving the number of grid lines on each axis."), 3, 3);
    _gridOffset = addDouble(tr("Grid Offset"), kGeoFuseParamGridOffset, tr("Moves the grid."), 3, 0.);
    _gridRounding = addChoice(tr("Grid Rounding"), kGeoFuseParamGridRounding, tr("Which grid line a coordinate snaps to."),
                              { option("nearest", tr("Nearest")), option("down", tr("Down")), option("up", tr("Up")) });
    _gridTolerance = addDouble(tr("Grid Tolerance"), kGeoFuseParamGridTolerance,
                               tr("How far a point may be from its snapped grid position, as a percentage of the grid cell size, and still snap."), 1, 10.);

    const KnobGroupPtr specifiedPointsGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Specified Points"), "specifiedPoints", true);
    _specifiedPointsGroup = specifiedPointsGroup;
    parent = specifiedPointsGroup;
    _targetPointsAttribute = addString(tr("Target Points Attribute"), kGeoFuseParamTargetPointsAttribute,
                                       tr("The integer point attribute naming the point each point snaps to."), "snap_to");
    _targetClass = addChoice(tr("Target Class"), kGeoFuseParamTargetClass, tr("What the target points attribute numbers."),
                             { option("point", tr("Point")) });

    const KnobGroupPtr attributeMatchingGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Attribute Matching"), "attributeMatching", false);
    _attributeMatchingGroup = attributeMatchingGroup;
    parent = attributeMatchingGroup;
    _useMatch = addBool(tr("Use Match Attribute"), kGeoFuseParamUseMatchAttribute,
                        tr("Only snaps points whose values of a point attribute meet the match condition."), false);
    _match = addString(tr("Match Attribute"), kGeoFuseParamMatchAttribute,
                       tr("The point attribute compared: a number, a vector or a string. With a target geometry it must exist on both."), "name");
    _matchCondition = addChoice(tr("Match Condition"), kGeoFuseParamMatchCondition, tr("Whether the values must be equal or differ."),
                                { option("equal", tr("Equal Attribute Values")), option("unequal", tr("Unequal Attribute Values")) });
    KnobDoublePtr matchTolerance = addDouble(tr("Match Tolerance"), kGeoFuseParamMatchTolerance,
                                             tr("How far apart numeric values may be, per component, and still be equal. Strings must be identical."), 1, 0.);
    matchTolerance->setMinimum(0.);
    _matchTolerance = matchTolerance;

    const KnobGroupPtr fusingGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Fusing"), "fusing", true);
    parent = fusingGroup;
    _fuse = addBool(tr("Fuse Snapped Points"), kGeoFuseParamFuseSnappedPoints,
                    tr("Merges the points that gather together into one: their vertices use the lowest-numbered target point among them."),
                    true);
    _keepFused = addBool(tr("Keep Fused Points"), kGeoFuseParamKeepFusedPoints,
                         tr("Keeps the points that fusing leaves without vertices instead of deleting them."), false);
    _removeDegenerate = addBool(tr("Remove Repeated Vertices And Degenerate Primitives"), kGeoFuseParamRemoveDegenerate,
                                tr("After fusing, removes consecutive vertices of a primitive that use one point, and deletes polygons left "
                                   "with fewer than three distinct points and polylines with fewer than two."),
                                true);
    _removeDegenerateUnused = addBool(tr("Remove Unused Points From Degenerate Primitives"), kGeoFuseParamRemoveDegenerateUnusedPoints,
                                      tr("Deletes the points of deleted degenerate primitives that nothing else uses."), true);
    _removeAllUnused = addBool(tr("Remove All Unused Points"), kGeoFuseParamRemoveAllUnusedPoints,
                               tr("Deletes every point no primitive uses, including ones that were unused before."), false);
    _recomputeNormals = addBool(tr("Recompute Affected Normals"), kGeoFuseParamRecomputeNormals,
                                tr("Recomputes point or vertex N, where it exists, around the points that snapped."), true);

    _attributesToSnap.create(this, page);
    _groupsToSnap.create(this, page);

    const KnobGroupPtr outputGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Output"), "output", false);
    parent = outputGroup;
    _useSnappedGroup = addBool(tr("Use Snapped Points Group"), kGeoFuseParamUseSnappedPointsGroup,
                               tr("Puts the points that snapped, and the points they gathered on, in a point group."), false);
    _snappedGroup = addString(tr("Snapped Points Group"), kGeoFuseParamSnappedPointsGroup, tr("The name of the group."), "snapped_points");
    _useSnappedDestination = addBool(tr("Use Snapped Destination Attribute"), kGeoFuseParamUseSnappedDestinationAttribute,
                                     tr("Writes, on every point that snapped, the number of the point it gathered on: in the output, or in the "
                                        "target geometry when one is connected. -1 for the other points."),
                                     false);
    _snappedDestination = addString(tr("Snapped Destination Attribute"), kGeoFuseParamSnappedDestinationAttribute,
                                    tr("The name of the integer point attribute."), "snapped_to");

    updateVisibility();
}

void
GeoFuse::updateVisibility()
{
    const KnobChoicePtr snapTo = _snapTo.lock();
    if (!snapTo) {
        return;
    }
    const int mode = snapTo->getValue();
    const auto show = [](const KnobIPtr& k, bool visible) {
        if (k) {
            k->setSecret(!visible);
        }
    };
    const auto enable = [](const KnobBoolWPtr& toggle, const KnobIPtr& k) {
        const KnobBoolPtr t = toggle.lock();
        if (t && k) {
            k->setAllDimensionsEnabled(t->getValue());
        }
    };
    const bool nearPoints = mode == eGeoFuseSnapToNearPoints;
    const bool grid = mode == eGeoFuseSnapToGrid;
    const bool specified = mode == eGeoFuseSnapToSpecifiedPoints;
    show(_nearPointsGroup.lock(), nearPoints);
    show(_attributeMatchingGroup.lock(), nearPoints);
    show(_gridGroup.lock(), grid);
    if (grid) {
        const KnobChoicePtr gridType = _gridType.lock();
        const int type = gridType ? gridType->getValue() : 0;
        show(_gridSpacing.lock(), type == eGeoFuseGridSpacing);
        show(_gridLines.lock(), type == eGeoFuseGridLines);
        show(_gridPower2.lock(), type == eGeoFuseGridPowerOf2Lines);
    }
    show(_specifiedPointsGroup.lock(), specified);

    if (const KnobChoicePtr output = _outputPositions.lock()) {
        if (const KnobStringPtr weight = _weightAttribute.lock()) {
            weight->setAllDimensionsEnabled(geoReduceUsesWeights(outputMethod(output->getValue())));
        }
    }
    enable(_useTargetGroup, _targetGroup.lock());
    if (const KnobBoolPtr modifyTarget = _modifyTarget.lock()) {
        const KnobBoolPtr useTargetGroup = _useTargetGroup.lock();
        modifyTarget->setAllDimensionsEnabled(useTargetGroup && useTargetGroup->getValue() && !getInput(1));
    }
    enable(_useRadius, _radius.lock());
    enable(_useMatch, _match.lock());
    enable(_useMatch, _matchCondition.lock());
    enable(_useMatch, _matchTolerance.lock());
    enable(_fuse, _keepFused.lock());
    enable(_removeDegenerate, _removeDegenerateUnused.lock());
    enable(_useSnappedGroup, _snappedGroup.lock());
    enable(_useSnappedDestination, _snappedDestination.lock());
}

void
GeoFuse::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    updateVisibility();
}

void
GeoFuse::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    _attributesToSnap.onKnobsAboutToBeLoaded(serialization);
    _groupsToSnap.onKnobsAboutToBeLoaded(serialization);
}

void
GeoFuse::onKnobsLoaded()
{
    _attributesToSnap.onKnobsLoaded();
    _groupsToSnap.onKnobsLoaded();
    updateVisibility();
}

bool
GeoFuse::knobChanged(KnobI* k,
                     ValueChangedReasonEnum /*reason*/,
                     ViewSpec /*view*/,
                     double /*time*/,
                     bool /*originatedFromMainThread*/)
{
    if (_attributesToSnap.onKnobChanged(k) || _groupsToSnap.onKnobChanged(k)) {
        return true;
    }
    const KnobI* watched[] = { _snapTo.lock().get(), _gridType.lock().get(), _outputPositions.lock().get(), _useTargetGroup.lock().get(),
                               _useRadius.lock().get(), _useMatch.lock().get(), _fuse.lock().get(), _removeDegenerate.lock().get(),
                               _useSnappedGroup.lock().get(), _useSnappedDestination.lock().get() };
    for (const KnobI* w : watched) {
        if (w && k == w) {
            updateVisibility();

            return true;
        }
    }

    return false;
}

GeoFuseParams
GeoFuse::readParams(double time,
                    ViewSpec view) const
{
    GeoFuseParams p;
    p.group = valueAt<std::string>(_group, p.group, time, view);
    p.useTargetGroup = valueAt<bool>(_useTargetGroup, p.useTargetGroup, time, view);
    p.targetGroup = valueAt<std::string>(_targetGroup, p.targetGroup, time, view);
    p.modifyTarget = valueAt<bool>(_modifyTarget, p.modifyTarget, time, view);
    p.positionAttribute = valueAt<std::string>(_positionAttribute, p.positionAttribute, time, view);
    p.snapTo = (GeoFuseSnapToEnum)std::clamp(valueAt<int>(_snapTo, (int)p.snapTo, time, view), 0, (int)eGeoFuseSnapToSpecifiedPoints);

    p.snapUsing = (GeoFuseUsingEnum)std::clamp(valueAt<int>(_using, (int)p.snapUsing, time, view), 0, (int)eGeoFuseUsingClosestTargetPoint);
    p.snapDistance = valueAt<double>(_snapDistance, p.snapDistance, time, view);
    p.outputPositions = std::clamp(valueAt<int>(_outputPositions, p.outputPositions, time, view), 0, kGeoFuseOutputPositionCount - 1);
    p.weightAttribute = valueAt<std::string>(_weightAttribute, p.weightAttribute, time, view);
    p.useRadiusAttribute = valueAt<bool>(_useRadius, p.useRadiusAttribute, time, view);
    p.radiusAttribute = valueAt<std::string>(_radius, p.radiusAttribute, time, view);
    p.useMatchAttribute = valueAt<bool>(_useMatch, p.useMatchAttribute, time, view);
    p.matchAttribute = valueAt<std::string>(_match, p.matchAttribute, time, view);
    p.matchCondition = (GeoFuseMatchConditionEnum)std::clamp(valueAt<int>(_matchCondition, (int)p.matchCondition, time, view), 0, (int)eGeoFuseMatchUnequal);
    p.matchTolerance = valueAt<double>(_matchTolerance, p.matchTolerance, time, view);

    p.gridType = (GeoFuseGridTypeEnum)std::clamp(valueAt<int>(_gridType, (int)p.gridType, time, view), 0, (int)eGeoFuseGridPowerOf2Lines);
    for (int d = 0; d < 3; ++d) {
        p.gridSpacing[std::size_t(d)] = valueAt<double>(_gridSpacing, p.gridSpacing[std::size_t(d)], time, view, d);
        p.gridLines[std::size_t(d)] = valueAt<int>(_gridLines, p.gridLines[std::size_t(d)], time, view, d);
        p.gridPower2[std::size_t(d)] = valueAt<int>(_gridPower2, p.gridPower2[std::size_t(d)], time, view, d);
        p.gridOffset[std::size_t(d)] = valueAt<double>(_gridOffset, p.gridOffset[std::size_t(d)], time, view, d);
    }
    p.gridRounding = (GeoFuseGridRoundingEnum)std::clamp(valueAt<int>(_gridRounding, (int)p.gridRounding, time, view), 0, (int)eGeoFuseGridRoundUp);
    p.gridTolerance = valueAt<double>(_gridTolerance, p.gridTolerance, time, view);

    p.targetPointsAttribute = valueAt<std::string>(_targetPointsAttribute, p.targetPointsAttribute, time, view);

    p.fuseSnappedPoints = valueAt<bool>(_fuse, p.fuseSnappedPoints, time, view);
    p.keepFusedPoints = valueAt<bool>(_keepFused, p.keepFusedPoints, time, view);
    p.removeDegenerate = valueAt<bool>(_removeDegenerate, p.removeDegenerate, time, view);
    p.removeDegenerateUnusedPoints = valueAt<bool>(_removeDegenerateUnused, p.removeDegenerateUnusedPoints, time, view);
    p.removeAllUnusedPoints = valueAt<bool>(_removeAllUnused, p.removeAllUnusedPoints, time, view);
    p.recomputeNormals = valueAt<bool>(_recomputeNormals, p.recomputeNormals, time, view);
    p.useSnappedPointsGroup = valueAt<bool>(_useSnappedGroup, p.useSnappedPointsGroup, time, view);
    p.snappedPointsGroup = valueAt<std::string>(_snappedGroup, p.snappedPointsGroup, time, view);
    p.useSnappedDestinationAttribute = valueAt<bool>(_useSnappedDestination, p.useSnappedDestinationAttribute, time, view);
    p.snappedDestinationAttribute = valueAt<std::string>(_snappedDestination, p.snappedDestinationAttribute, time, view);

    for (int block = 1; block <= _attributesToSnap.getBlockCount(); ++block) {
        GeoFuseAttributeSnap e;
        if (const KnobChoicePtr k = _attributesToSnap.getKnob<KnobChoice>(block, kGeoFuseParamAttributeSnapOutputValues)) {
            e.outputValues = std::clamp(k->getValueAtTime(time, 0, view), 0, kGeoFuseOutputValueCount - 1);
        }
        if (const KnobStringPtr k = _attributesToSnap.getKnob<KnobString>(block, kGeoFuseParamAttributeSnapPointAttributes)) {
            e.pointAttributes = k->getValueAtTime(time, 0, view);
        }
        if (const KnobStringPtr k = _attributesToSnap.getKnob<KnobString>(block, kGeoFuseParamAttributeSnapWeightAttribute)) {
            e.weightAttribute = k->getValueAtTime(time, 0, view);
        }
        p.attributesToSnap.push_back(std::move(e));
    }
    for (int block = 1; block <= _groupsToSnap.getBlockCount(); ++block) {
        GeoFuseGroupSnap e;
        if (const KnobChoicePtr k = _groupsToSnap.getKnob<KnobChoice>(block, kGeoFuseParamGroupSnapPropagation)) {
            e.propagation = (GeoFuseGroupPropagationEnum)std::clamp(k->getValueAtTime(time, 0, view), 0, (int)eGeoFuseGroupMostCommon);
        }
        if (const KnobStringPtr k = _groupsToSnap.getKnob<KnobString>(block, kGeoFuseParamGroupSnapPointGroupNames)) {
            e.pointGroupNames = k->getValueAtTime(time, 0, view);
        }
        p.groupsToSnap.push_back(std::move(e));
    }

    return p;
}

StatusEnum
GeoFuse::renderGeometry(const GeoRenderActionArgs& args,
                        GeoDetailConstPtr* outputDetail,
                        std::string* errorMessage)
{
    const GeoFuseParams p = readParams(args.time, args.view);
    const GeoDetailConstPtr target = args.getInputDetail(1);

    std::vector<std::string> warnings;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&p, &target, &warnings](GeoDetailBuilder& detail, std::string* error) {
        try {
            return fusePoints(detail, target.get(), p, error, &warnings) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
    if (status != eStatusOK || warnings.empty()) {
        clearPersistentMessage(false);
    } else {
        std::string text;
        for (const std::string& w : warnings) {
            text += (text.empty() ? "" : "\n") + w;
        }
        setPersistentMessage(eMessageTypeWarning, text);
    }

    return status;
}

NATRON_NAMESPACE_EXIT
