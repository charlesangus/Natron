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

#include "GeoClean.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

NATRON_NAMESPACE_ENTER

namespace {

template <typename T>
T
valueAt(const std::weak_ptr<Knob<T>>& knob,
        T fallback,
        double time,
        ViewSpec view)
{
    if (const std::shared_ptr<Knob<T>> locked = knob.lock()) {
        return locked->getValueAtTime(time, 0, view);
    }

    return fallback;
}

typedef std::pair<GeoOffset, GeoOffset> OffsetPair;

bool
isFaceType(GeoPrimitiveTypeEnum type)
{
    return type == eGeoPrimitivePolygon || type == eGeoPrimitivePolyline;
}

bool
isSelected(const GeoElementMask& mask,
           GeoOffset prim)
{
    return std::size_t(prim) < mask.size() && mask[std::size_t(prim)];
}

/** Copies attributes and group membership of class @p cls from source offsets to destination offsets (destination first). */
void
copyElements(GeoDetailBuilder& builder,
             const GeoDetail& source,
             GeoAttribClassEnum cls,
             std::span<const OffsetPair> pairs)
{
    if (pairs.empty()) {
        return;
    }
    for (std::size_t i = 0; i < source.attributeCount(cls); ++i) {
        const GeoAttribute& from = source.attribute(cls, i);
        GeoAttribute* to = (cls == eGeoAttribClassPoint && from.name() == GeoDetail::kPositionName)
            ? &builder.positionForWriting()
            : builder.attributeForWriting(cls, from.name());
        if (!to) {
            continue;
        }
        for (const OffsetPair& pair : pairs) {
            geoCopyElement(*to, std::size_t(pair.first), from, std::size_t(pair.second));
        }
    }
    for (const std::string& name : source.groupNames(cls)) {
        const GeoElementGroup* from = source.findGroup(cls, name);
        GeoElementGroup* to = builder.groupForWriting(cls, name);
        if (!from || !to) {
            continue;
        }
        for (const OffsetPair& pair : pairs) {
            const bool member = from->contains(pair.second);
            if (to->contains(pair.first) != member) {
                to->set(pair.first, member);
            }
        }
    }
}

struct EdgeUse {
    GeoOffset prim;
    bool forward;
};

/** Every polygon traversal of the undirected edge a-b; forward means the polygon runs a to b. */
void
edgeUsers(const GeoDetail& detail,
          const GeoReverseTopology& reverse,
          GeoOffset a,
          GeoOffset b,
          std::vector<EdgeUse>& out)
{
    out.clear();
    if (a == b) {
        return;
    }
    for (const GeoOffset w : reverse.pointVertices(a)) {
        const GeoOffset prim = detail.vertexPrimitive(w);
        if (detail.primitiveType(prim) != eGeoPrimitivePolygon) {
            continue;
        }
        const GeoVertexRange range = detail.primitiveVertices(prim);
        if (range.count < 3) {
            continue;
        }
        const GeoOffset i = w - range.start;
        const GeoOffset next = detail.vertexPoint(range.start + (i + 1) % range.count);
        const GeoOffset prev = detail.vertexPoint(range.start + (i + range.count - 1) % range.count);
        if (next == b) {
            out.push_back({ prim, true });
        }
        if (prev == b) {
            out.push_back({ prim, false });
        }
    }
}

double
polygonArea(const std::vector<std::array<double, 3>>& pts)
{
    double n[3] = { 0., 0., 0. };
    for (std::size_t i = 0; i < pts.size(); ++i) {
        const std::array<double, 3>& a = pts[i];
        const std::array<double, 3>& b = pts[(i + 1) % pts.size()];
        n[0] += a[1] * b[2] - a[2] * b[1];
        n[1] += a[2] * b[0] - a[0] * b[2];
        n[2] += a[0] * b[1] - a[1] * b[0];
    }

    return 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
}

double
extentOf(const std::vector<std::array<double, 3>>& pts)
{
    double extent = 0.;
    for (int axis = 0; axis < 3; ++axis) {
        double lo = pts.front()[std::size_t(axis)];
        double hi = lo;
        for (const auto& p : pts) {
            lo = std::min(lo, p[std::size_t(axis)]);
            hi = std::max(hi, p[std::size_t(axis)]);
        }
        extent = std::max(extent, hi - lo);
    }

    return extent;
}

struct Rebuild {
    GeoOffset oldPrim;
    std::vector<GeoOffset> keep;
};

void
removeDegenerate(GeoDetailBuilder& builder,
                 GeoElementMask& mask,
                 double tolerance)
{
    const GeoDetail snapshot = builder.detail();
    const std::vector<std::array<double, 3>> positions = geoPointPositions(snapshot);
    std::vector<GeoOffset> doomed;
    std::vector<Rebuild> rebuilds;
    snapshot.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoPrimitiveTypeEnum type = snapshot.primitiveType(prim);
        if (!isFaceType(type) || !isSelected(mask, prim)) {
            return;
        }
        const bool polygon = type == eGeoPrimitivePolygon;
        const GeoVertexRange range = snapshot.primitiveVertices(prim);
        std::vector<GeoOffset> keep;
        for (GeoOffset i = 0; i < range.count; ++i) {
            if (!keep.empty() && snapshot.vertexPoint(range.start + keep.back()) == snapshot.vertexPoint(range.start + i)) {
                continue;
            }
            keep.push_back(i);
        }
        if (polygon && keep.size() > 1 && snapshot.vertexPoint(range.start + keep.front()) == snapshot.vertexPoint(range.start + keep.back())) {
            keep.pop_back();
        }
        std::set<GeoOffset> distinct;
        std::vector<std::array<double, 3>> pts;
        for (const GeoOffset i : keep) {
            const GeoOffset point = snapshot.vertexPoint(range.start + i);
            distinct.insert(point);
            pts.push_back(positions[std::size_t(point)]);
        }
        if (distinct.size() < (polygon ? 3u : 2u)) {
            doomed.push_back(prim);

            return;
        }
        if (polygon) {
            const double extent = extentOf(pts);
            if (polygonArea(pts) <= std::max(tolerance, 1e-12 * extent * extent)) {
                doomed.push_back(prim);

                return;
            }
        }
        if (GeoOffset(keep.size()) != range.count) {
            rebuilds.push_back({ prim, std::move(keep) });
        }
    });

    std::vector<OffsetPair> primPairs;
    std::vector<OffsetPair> vertexPairs;
    std::vector<GeoOffset> created;
    for (const Rebuild& r : rebuilds) {
        const GeoVertexRange range = snapshot.primitiveVertices(r.oldPrim);
        std::vector<GeoOffset> points;
        for (const GeoOffset i : r.keep) {
            points.push_back(snapshot.vertexPoint(range.start + i));
        }
        const GeoOffset made = builder.appendPrimitive(snapshot.primitiveType(r.oldPrim), points);
        created.push_back(made);
        primPairs.emplace_back(made, r.oldPrim);
        const GeoOffset start = builder.detail().primitiveVertices(made).start;
        for (std::size_t k = 0; k < r.keep.size(); ++k) {
            vertexPairs.emplace_back(start + GeoOffset(k), range.start + r.keep[k]);
        }
        doomed.push_back(r.oldPrim);
    }
    copyElements(builder, snapshot, eGeoAttribClassPrimitive, primPairs);
    copyElements(builder, snapshot, eGeoAttribClassVertex, vertexPairs);
    mask.resize(builder.detail().elementOffsetSize(eGeoAttribClassPrimitive), 0);
    for (const GeoOffset made : created) {
        mask[std::size_t(made)] = 1;
    }
    if (!doomed.empty()) {
        builder.deletePrimitives(doomed, false);
    }
}

void
removeDuplicates(GeoDetailBuilder& builder,
                 const GeoElementMask& mask)
{
    const GeoDetail& detail = builder.detail();
    std::map<std::vector<GeoOffset>, GeoOffset> seen;
    std::vector<GeoOffset> doomed;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoPrimitiveTypeEnum type = detail.primitiveType(prim);
        if (!isFaceType(type) || !isSelected(mask, prim)) {
            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(prim);
        std::vector<GeoOffset> forward;
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            forward.push_back(detail.vertexPoint(v));
        }
        std::vector<GeoOffset> best;
        std::vector<GeoOffset> backward(forward.rbegin(), forward.rend());
        if (type == eGeoPrimitivePolyline) {
            best = std::min(forward, backward);
        } else {
            for (const std::vector<GeoOffset>* sequence : { &forward, &backward }) {
                for (std::size_t r = 0; r < sequence->size(); ++r) {
                    std::vector<GeoOffset> rotated(sequence->begin() + std::ptrdiff_t(r), sequence->end());
                    rotated.insert(rotated.end(), sequence->begin(), sequence->begin() + std::ptrdiff_t(r));
                    if (best.empty() || rotated < best) {
                        best = std::move(rotated);
                    }
                }
            }
        }
        best.insert(best.begin(), GeoOffset(type));
        if (!seen.emplace(std::move(best), prim).second) {
            doomed.push_back(prim);
        }
    });
    if (!doomed.empty()) {
        builder.deletePrimitives(doomed, false);
    }
}

void
fixWinding(GeoDetailBuilder& builder,
           const GeoElementMask& mask)
{
    const GeoDetail snapshot = builder.detail();
    const std::shared_ptr<const GeoReverseTopology> reverse = snapshot.reverseTopology();
    std::vector<GeoOffset> faces;
    snapshot.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (snapshot.primitiveType(prim) == eGeoPrimitivePolygon && isSelected(mask, prim)) {
            faces.push_back(prim);
        }
    });
    const std::size_t size = snapshot.elementOffsetSize(eGeoAttribClassPrimitive);
    std::vector<char> visited(size, 0);
    std::vector<char> flip(size, 0);
    std::vector<EdgeUse> users;
    for (const GeoOffset seed : faces) {
        if (visited[std::size_t(seed)]) {
            continue;
        }
        visited[std::size_t(seed)] = 1;
        std::deque<GeoOffset> queue { seed };
        while (!queue.empty()) {
            const GeoOffset prim = queue.front();
            queue.pop_front();
            const GeoVertexRange range = snapshot.primitiveVertices(prim);
            const bool runsForward = !flip[std::size_t(prim)];
            for (GeoOffset i = 0; i < range.count; ++i) {
                const GeoOffset a = snapshot.vertexPoint(range.start + i);
                const GeoOffset b = snapshot.vertexPoint(range.start + (i + 1) % range.count);
                edgeUsers(snapshot, *reverse, a, b, users);
                if (users.size() != 2) {
                    continue;
                }
                const EdgeUse& other = users[0].prim == prim ? users[1] : users[0];
                if (other.prim == prim || users[0].prim == users[1].prim) {
                    continue;
                }
                if (!isSelected(mask, other.prim) || visited[std::size_t(other.prim)]) {
                    continue;
                }
                visited[std::size_t(other.prim)] = 1;
                flip[std::size_t(other.prim)] = other.forward == runsForward;
                queue.push_back(other.prim);
            }
        }
    }

    std::vector<OffsetPair> vertexPairs;
    std::vector<std::pair<GeoOffset, GeoOffset>> rewires;
    for (const GeoOffset prim : faces) {
        if (!flip[std::size_t(prim)]) {
            continue;
        }
        const GeoVertexRange range = snapshot.primitiveVertices(prim);
        for (GeoOffset k = 0; k < range.count; ++k) {
            const GeoOffset source = range.start + (range.count - 1 - k);
            vertexPairs.emplace_back(range.start + k, source);
            rewires.emplace_back(range.start + k, snapshot.vertexPoint(source));
        }
    }
    copyElements(builder, snapshot, eGeoAttribClassVertex, vertexPairs);
    for (const auto& [vertex, point] : rewires) {
        builder.setVertexPoint(vertex, point);
    }
}

struct Split {
    GeoOffset point;
    std::vector<GeoOffset> vertices;
};

GeoOffset
findRoot(std::vector<std::size_t>& parent,
         std::size_t i)
{
    while (parent[i] != i) {
        parent[i] = parent[parent[i]];
        i = parent[i];
    }

    return GeoOffset(i);
}

void
makeManifold(GeoDetailBuilder& builder,
             const GeoElementMask& mask)
{
    const GeoDetail snapshot = builder.detail();
    const std::shared_ptr<const GeoReverseTopology> reverse = snapshot.reverseTopology();
    std::vector<Split> splits;
    std::vector<EdgeUse> users;
    snapshot.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        std::vector<GeoOffset> vertices;
        std::vector<GeoOffset> prims;
        for (const GeoOffset v : reverse->pointVertices(point)) {
            const GeoOffset prim = snapshot.vertexPrimitive(v);
            if (snapshot.primitiveType(prim) != eGeoPrimitivePolygon) {
                continue;
            }
            vertices.push_back(v);
            if (prims.empty() || prims.back() != prim) {
                prims.push_back(prim);
            }
        }
        if (prims.size() < 2) {
            return;
        }
        std::vector<std::size_t> parent(prims.size());
        std::iota(parent.begin(), parent.end(), std::size_t(0));
        auto indexOf = [&prims](GeoOffset prim) {
            return std::size_t(std::lower_bound(prims.begin(), prims.end(), prim) - prims.begin());
        };
        for (const GeoOffset v : vertices) {
            const GeoOffset prim = snapshot.vertexPrimitive(v);
            const GeoVertexRange range = snapshot.primitiveVertices(prim);
            const GeoOffset i = v - range.start;
            const GeoOffset neighbours[2] = { snapshot.vertexPoint(range.start + (i + 1) % range.count),
                                              snapshot.vertexPoint(range.start + (i + range.count - 1) % range.count) };
            for (const GeoOffset neighbour : neighbours) {
                edgeUsers(snapshot, *reverse, point, neighbour, users);
                if (users.size() == 2 && users[0].prim != users[1].prim) {
                    const GeoOffset a = findRoot(parent, indexOf(users[0].prim));
                    const GeoOffset b = findRoot(parent, indexOf(users[1].prim));
                    parent[std::size_t(a)] = std::size_t(b);
                }
            }
        }
        std::vector<GeoOffset> roots;
        std::vector<Split> fans;
        for (const GeoOffset v : vertices) {
            const GeoOffset root = findRoot(parent, indexOf(snapshot.vertexPrimitive(v)));
            std::size_t fan = 0;
            while (fan < roots.size() && roots[fan] != root) {
                ++fan;
            }
            if (fan == roots.size()) {
                roots.push_back(root);
                fans.push_back({ point, {} });
            }
            if (fan > 0 && isSelected(mask, snapshot.vertexPrimitive(v))) {
                fans[fan].vertices.push_back(v);
            }
        }
        for (std::size_t fan = 1; fan < fans.size(); ++fan) {
            if (!fans[fan].vertices.empty()) {
                splits.push_back(std::move(fans[fan]));
            }
        }
    });
    if (splits.empty()) {
        return;
    }

    const GeoOffset first = builder.appendPoints(GeoIndex(splits.size()));
    std::vector<OffsetPair> pointPairs;
    for (std::size_t s = 0; s < splits.size(); ++s) {
        pointPairs.emplace_back(first + GeoOffset(s), splits[s].point);
    }
    copyElements(builder, snapshot, eGeoAttribClassPoint, pointPairs);
    for (std::size_t s = 0; s < splits.size(); ++s) {
        for (const GeoOffset v : splits[s].vertices) {
            builder.setVertexPoint(v, first + GeoOffset(s));
        }
    }
}

void
removeUnusedPoints(GeoDetailBuilder& builder)
{
    const GeoDetail& detail = builder.detail();
    const std::shared_ptr<const GeoReverseTopology> reverse = detail.reverseTopology();
    std::vector<GeoOffset> unused;
    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        if (reverse->pointVertices(point).empty()) {
            unused.push_back(point);
        }
    });
    if (!unused.empty()) {
        builder.deletePoints(unused, eGeoPointDeleteKeepReferenced);
    }
}
} // anonymous namespace

bool
GeoClean::clean(GeoDetailBuilder& builder,
                const GeoCleanParams& params,
                std::string* error)
{
    GeoElementMask mask(builder.detail().elementOffsetSize(eGeoAttribClassPrimitive), 0);
    if (!geoSelectElements(builder.detail(), eGeoAttribClassPrimitive, params.group, &mask, error)) {
        return false;
    }
    if (params.removeDegenerate) {
        removeDegenerate(builder, mask, params.degenerateTolerance);
    }
    if (params.removeDuplicates) {
        removeDuplicates(builder, mask);
    }
    if (params.fixWinding) {
        fixWinding(builder, mask);
    }
    if (params.makeManifold) {
        makeManifold(builder, mask);
    }
    if (params.removeUnusedPoints) {
        removeUnusedPoints(builder);
    }

    return true;
}

GeoClean::GeoClean(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoClean::~GeoClean()
{
}

const NodeSpec*
GeoClean::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoClean::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoCleanParamGroup);
    group->setHintToolTip(tr("The primitives to repair: element numbers and ranges (0-10, 0-20:2), group names or globs, "
                             "* for everything, @attribute comparisons, and the prefixes ! (everything the term does not "
                             "select) and ^ (remove the term's elements). Blank means every primitive. Unused points are "
                             "removed from the whole geometry whatever the group.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    KnobBoolPtr degenerate = AppManager::createKnob<KnobBool>(this, tr("Remove Degenerate").toStdString());
    degenerate->setName(kGeoCleanParamRemoveDegenerate);
    degenerate->setHintToolTip(tr("Deletes polygons with zero area or fewer than three distinct points and polylines with fewer than "
                                  "two. Vertices that repeat the previous point are dropped from the primitives that stay.")
                                   .toStdString());
    degenerate->setDefaultValue(true);
    degenerate->setAnimationEnabled(false);
    page->addKnob(degenerate);
    _removeDegenerate = degenerate;

    KnobDoublePtr tolerance = AppManager::createKnob<KnobDouble>(this, tr("Degenerate Tolerance").toStdString());
    tolerance->setName(kGeoCleanParamDegenerateTolerance);
    tolerance->setHintToolTip(tr("Polygons whose area is at most this are degenerate. Zero deletes only polygons that are flat "
                                 "to rounding error.")
                                  .toStdString());
    tolerance->setDefaultValue(0.);
    tolerance->setMinimum(0.);
    tolerance->setDisplayMinimum(0.);
    tolerance->setDisplayMaximum(1.);
    tolerance->setAnimationEnabled(false);
    page->addKnob(tolerance);
    _degenerateTolerance = tolerance;

    KnobBoolPtr duplicates = AppManager::createKnob<KnobBool>(this, tr("Remove Duplicates").toStdString());
    duplicates->setName(kGeoCleanParamRemoveDuplicates);
    duplicates->setHintToolTip(tr("Deletes a primitive that uses the same points as an earlier one, whichever vertex it starts at "
                                  "and whichever way it runs.")
                                   .toStdString());
    duplicates->setDefaultValue(true);
    duplicates->setAnimationEnabled(false);
    page->addKnob(duplicates);
    _removeDuplicates = duplicates;

    KnobBoolPtr winding = AppManager::createKnob<KnobBool>(this, tr("Fix Winding").toStdString());
    winding->setName(kGeoCleanParamFixWinding);
    winding->setHintToolTip(tr("Reverses polygons so neighbours that share an edge agree on their direction. In each connected "
                               "surface the first polygon keeps its direction and the others follow it.")
                                .toStdString());
    winding->setDefaultValue(false);
    winding->setAnimationEnabled(false);
    page->addKnob(winding);
    _fixWinding = winding;

    KnobBoolPtr manifold = AppManager::createKnob<KnobBool>(this, tr("Make Manifold").toStdString());
    manifold->setName(kGeoCleanParamMakeManifold);
    manifold->setHintToolTip(tr("Splits points where polygons meet only at the point or along an edge three or more polygons "
                                "share. Each separate fan of polygons around such a point gets its own copy of the point.")
                                 .toStdString());
    manifold->setDefaultValue(false);
    manifold->setAnimationEnabled(false);
    page->addKnob(manifold);
    _makeManifold = manifold;

    KnobBoolPtr unused = AppManager::createKnob<KnobBool>(this, tr("Remove Unused Points").toStdString());
    unused->setName(kGeoCleanParamRemoveUnusedPoints);
    unused->setHintToolTip(tr("Deletes every point no primitive uses.").toStdString());
    unused->setDefaultValue(true);
    unused->setAnimationEnabled(false);
    page->addKnob(unused);
    _removeUnusedPoints = unused;
}

StatusEnum
GeoClean::renderGeometry(const GeoRenderActionArgs& args,
                         GeoDetailConstPtr* outputDetail,
                         std::string* errorMessage)
{
    GeoCleanParams p;
    p.group = valueAt<std::string>(_group, p.group, args.time, args.view);
    p.removeDegenerate = valueAt<bool>(_removeDegenerate, p.removeDegenerate, args.time, args.view);
    p.degenerateTolerance = valueAt<double>(_degenerateTolerance, p.degenerateTolerance, args.time, args.view);
    p.removeUnusedPoints = valueAt<bool>(_removeUnusedPoints, p.removeUnusedPoints, args.time, args.view);
    p.removeDuplicates = valueAt<bool>(_removeDuplicates, p.removeDuplicates, args.time, args.view);
    p.fixWinding = valueAt<bool>(_fixWinding, p.fixWinding, args.time, args.view);
    p.makeManifold = valueAt<bool>(_makeManifold, p.makeManifold, args.time, args.view);

    return renderGeometryFromInput(args, 0, [&p](GeoDetailBuilder& detail, std::string* error) {
        try {
            return clean(detail, p, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
