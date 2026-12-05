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

#include "GeoBoolean.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoConnectivity.h"
#include "Engine/Geo/GeoMeshArrangement.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoWindingLabels.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef std::array<double, 3> Vec3;

enum : std::uint8_t {
    kGroupAInsideB = 1,
    kGroupAOutsideB = 2,
    kGroupBInsideA = 4,
    kGroupBOutsideA = 8,
};

struct Emission {
    std::int32_t piece = 0;
    std::int32_t triangle = 0;
    // The output face points the other way from the arrangement triangle.
    bool flip = false;
    std::uint8_t groups = 0;
};

struct OutCorner {
    std::int32_t point = 0;
    // The arrangement triangle and corner whose interpolation weights give the attributes.
    std::int32_t triangle = 0;
    int corner = 0;
    // When valid, the vertex attributes are copied from this vertex of the merged input.
    GeoOffset sourceVertex = GeoIndexMap::kInvalidOffset;
    // The seam classes of the polygon side from this corner to the next.
    std::uint8_t seamMask = 0;
};

struct OutPolygon {
    std::int32_t piece = 0;
    GeoOffset sourcePrimitive = GeoIndexMap::kInvalidOffset;
    bool flip = false;
    std::uint8_t groups = 0;
    std::vector<OutCorner> corners;
};

typedef bool (*PieceRule)(bool inA, bool inB);

bool
ruleUnion(bool a,
          bool b)
{
    return a || b;
}

bool
ruleIntersect(bool a,
              bool b)
{
    return a && b;
}

bool
ruleAMinusB(bool a,
            bool b)
{
    return a && !b;
}

bool
ruleBMinusA(bool a,
            bool b)
{
    return b && !a;
}

bool
ruleOnlyA(bool a,
          bool /*b*/)
{
    return a;
}

bool
ruleOnlyB(bool /*a*/,
          bool b)
{
    return b;
}

bool
ruleExactlyOne(bool a,
               bool b)
{
    return a != b;
}

bool
isBlank(std::string_view s)
{
    return std::all_of(s.begin(), s.end(), [](char c) {
        return std::isspace((unsigned char)c) != 0;
    });
}

bool
inMask(const GeoElementMask& mask,
       GeoOffset offset)
{
    return offset >= 0 && std::size_t(offset) < mask.size() && mask[std::size_t(offset)] != 0;
}

bool
hasIdentityWeights(const GeoMeshArrangement::Triangle& t)
{
    for (int c = 0; c < 3; ++c) {
        for (int i = 0; i < 3; ++i) {
            if (t.weights[std::size_t(c)][std::size_t(i)] != (c == i ? 1. : 0.)) {
                return false;
            }
        }
    }

    return true;
}

// The edge slot of the triangle side joining corners ca and cb.
int
sideBetween(int ca,
            int cb)
{
    return (ca + 1) % 3 == cb ? ca : cb;
}

Vec3
unitNormal(const GeoMeshArrangement& arr,
           std::int32_t t,
           bool flip)
{
    Vec3 n = arr.triangleNormal(t);
    const double l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    const double s = l > 0. ? (flip ? -1. : 1.) / l : 0.;

    return { n[0] * s, n[1] * s, n[2] * s };
}

void
negateIfNormal(GeoAttribute& attribute,
               std::size_t offset)
{
    if (attribute.typeInfo() != eGeoTypeInfoNormal || !geoIsNumeric(attribute)) {
        return;
    }
    std::vector<double> v(std::size_t(attribute.tupleSize()));
    geoReadNumeric(attribute, offset, v);
    for (double& x : v) {
        x = -x;
    }
    geoWriteNumeric(attribute, offset, v);
}

enum : std::uint8_t {
    kSeamAA = 1,
    kSeamBB = 2,
    kSeamAB = 4,
};

std::uint64_t
pairKey(std::int32_t a,
        std::int32_t b)
{
    if (a > b) {
        std::swap(a, b);
    }

    return (std::uint64_t(std::uint32_t(a)) << 32) | std::uint64_t(std::uint32_t(b));
}

// A seam is between two sets of A when only A's triangles use its edge, and so on. With one set
// operating on itself every seam is within A.
std::uint8_t
seamClassOf(const GeoMeshArrangement& arr,
            const GeoMeshArrangement::Edge& edge,
            bool allA)
{
    if (allA) {
        return kSeamAA;
    }
    bool has[2] = { false, false };
    for (std::int32_t i = 0; i < edge.triangleCount; ++i) {
        const std::int32_t operand = arr.triangles[std::size_t(arr.edgeTriangles[std::size_t(edge.firstTriangle + i)])].operand;
        if (operand == 0 || operand == 1) {
            has[operand] = true;
        }
    }
    if (has[0] && has[1]) {
        return kSeamAB;
    }

    return has[1] ? kSeamBB : kSeamAA;
}

std::size_t
sharedPoints(const GeoMeshArrangementInput::Triangle& x,
             const GeoMeshArrangementInput::Triangle& y)
{
    std::size_t shared = 0;
    for (std::int32_t px : x.points) {
        shared += std::count(y.points.begin(), y.points.end(), px);
    }

    return shared;
}

// The seam edges of the classes in @p wanted chained into maximal polylines. A chain ends where
// the curve branches or stops; a curve that loops comes out closed, repeating its first point.
GeoDetail
seamCurves(const GeoMeshArrangement& arr,
           const std::vector<std::uint8_t>& edgeClass,
           std::uint8_t wanted)
{
    std::vector<std::int32_t> start(arr.points.size() + 1, 0);
    std::vector<std::int32_t> selected;
    for (std::size_t e = 0; e < arr.edges.size(); ++e) {
        if (arr.edges[e].seam && (edgeClass[e] & wanted)) {
            selected.push_back(std::int32_t(e));
            ++start[std::size_t(arr.edges[e].points[0]) + 1];
            ++start[std::size_t(arr.edges[e].points[1]) + 1];
        }
    }
    for (std::size_t i = 1; i < start.size(); ++i) {
        start[i] += start[i - 1];
    }
    std::vector<std::int32_t> incident(std::size_t(start.back()));
    std::vector<std::int32_t> fill(start.begin(), start.end() - 1);
    for (std::int32_t e : selected) {
        for (std::int32_t pt : arr.edges[std::size_t(e)].points) {
            incident[std::size_t(fill[std::size_t(pt)]++)] = e;
        }
    }
    const auto degree = [&](std::int32_t pt) {
        return start[std::size_t(pt) + 1] - start[std::size_t(pt)];
    };

    std::vector<char> used(arr.edges.size(), 0);
    std::vector<std::vector<std::int32_t>> chains;
    const auto walk = [&](std::int32_t from, std::int32_t edge) {
        std::vector<std::int32_t> chain = { from };
        std::int32_t at = from;
        std::int32_t e = edge;
        for (;;) {
            used[std::size_t(e)] = 1;
            const auto& ends = arr.edges[std::size_t(e)].points;
            at = ends[0] == at ? ends[1] : ends[0];
            chain.push_back(at);
            if (degree(at) != 2 || at == chain[0]) {
                break;
            }
            std::int32_t next = -1;
            for (std::int32_t k = start[std::size_t(at)]; k < start[std::size_t(at) + 1]; ++k) {
                if (!used[std::size_t(incident[std::size_t(k)])]) {
                    next = incident[std::size_t(k)];
                    break;
                }
            }
            if (next < 0) {
                break;
            }
            e = next;
        }
        chains.push_back(std::move(chain));
    };
    for (std::size_t pt = 0; pt < arr.points.size(); ++pt) {
        const std::int32_t d = degree(std::int32_t(pt));
        if (d == 0 || d == 2) {
            continue;
        }
        for (std::int32_t k = start[pt]; k < start[pt + 1]; ++k) {
            if (!used[std::size_t(incident[std::size_t(k)])]) {
                walk(std::int32_t(pt), incident[std::size_t(k)]);
            }
        }
    }
    for (std::int32_t e : selected) {
        if (!used[std::size_t(e)]) {
            walk(arr.edges[std::size_t(e)].points[0], e);
        }
    }

    std::vector<std::int32_t> slot(arr.points.size(), -1);
    std::vector<std::int32_t> usedPoints;
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (const std::vector<std::int32_t>& chain : chains) {
        counts.push_back(std::int32_t(chain.size()));
        for (std::int32_t pt : chain) {
            if (slot[std::size_t(pt)] < 0) {
                slot[std::size_t(pt)] = std::int32_t(usedPoints.size());
                usedPoints.push_back(pt);
            }
            corners.push_back(slot[std::size_t(pt)]);
        }
    }
    GeoDetailBuilder builder;
    if (!usedPoints.empty()) {
        const GeoOffset first = builder.appendPoints(GeoIndex(usedPoints.size()));
        for (std::size_t i = 0; i < usedPoints.size(); ++i) {
            const Vec3& pos = arr.points[std::size_t(usedPoints[i])];
            builder.setPointPosition(first + GeoOffset(i), pos[0], pos[1], pos[2]);
        }
        for (GeoOffset& c : corners) {
            c += first;
        }
        builder.appendPrimitives(eGeoPrimitivePolyline, counts, corners);
    }

    return builder.finish();
}

// Whether q, p, r run straight on, p between q and r.
bool
isInline(const Vec3& q,
         const Vec3& p,
         const Vec3& r)
{
    const Vec3 u = { p[0] - q[0], p[1] - q[1], p[2] - q[2] };
    const Vec3 v = { r[0] - p[0], r[1] - p[1], r[2] - p[2] };
    const double lu = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    const double lv = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (lu == 0. || lv == 0.) {
        return false;
    }
    const Vec3 c = { u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0] };
    const double dot = u[0] * v[0] + u[1] * v[1] + u[2] * v[2];

    return dot > 0. && std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]) <= 1e-9 * lu * lv;
}

// A seam point is dropped from the polygons using it only when it is inline in all of them, and
// every one of them has more than three corners: a neighbour that keeps the point as a corner
// would be left with a T-junction.
void
dropInlineSeamPoints(const GeoMeshArrangement& arr,
                     const std::vector<char>& seamPoint,
                     std::vector<OutPolygon>& polygons)
{
    const auto keyOf = [](const OutPolygon& poly, const OutCorner& c) {
        return (std::uint64_t(std::uint32_t(poly.piece)) << 32) | std::uint64_t(std::uint32_t(c.point));
    };
    // Per (piece, point): corners using it, and corners where it is inline.
    std::unordered_map<std::uint64_t, std::pair<int, int>> uses;
    for (const OutPolygon& poly : polygons) {
        const std::size_t n = poly.corners.size();
        for (std::size_t i = 0; i < n; ++i) {
            const OutCorner& c = poly.corners[i];
            if (!seamPoint[std::size_t(c.point)]) {
                continue;
            }
            std::pair<int, int>& use = uses[keyOf(poly, c)];
            ++use.first;
            if (n > 3 && isInline(arr.points[std::size_t(poly.corners[(i + n - 1) % n].point)], arr.points[std::size_t(c.point)], arr.points[std::size_t(poly.corners[(i + 1) % n].point)])) {
                ++use.second;
            }
        }
    }
    for (OutPolygon& poly : polygons) {
        const std::size_t n = poly.corners.size();
        std::vector<char> drop(n, 0);
        std::size_t kept = n;
        for (std::size_t i = 0; i < n; ++i) {
            const OutCorner& c = poly.corners[i];
            if (seamPoint[std::size_t(c.point)]) {
                const std::pair<int, int>& use = uses[keyOf(poly, c)];
                drop[i] = use.first == use.second;
            }
            if (!drop[i] && kept == n) {
                kept = i;
            }
        }
        const std::size_t dropped = std::size_t(std::count(drop.begin(), drop.end(), 1));
        if (dropped == 0 || n - dropped < 3) {
            continue;
        }
        std::vector<OutCorner> out;
        for (std::size_t j = 0; j < n; ++j) {
            const std::size_t i = (kept + j) % n;
            if (drop[i]) {
                out.back().seamMask |= poly.corners[i].seamMask;
            } else {
                out.push_back(poly.corners[i]);
            }
        }
        poly.corners = std::move(out);
    }
}

// Fuses the points of polygon sides shorter than @p threshold when either end is on a seam,
// until no such side is left, then removes the polygons that shrink below three corners. A
// fused point stays where the seam point (or else the lower numbered point) is.
void
collapseTinySeamSides(const GeoMeshArrangement& arr,
                      std::vector<char>& seamPoint,
                      double threshold,
                      std::vector<OutPolygon>& polygons)
{
    std::vector<std::pair<std::int32_t, std::int32_t>> sides;
    for (const OutPolygon& poly : polygons) {
        const std::size_t n = poly.corners.size();
        for (std::size_t i = 0; i < n; ++i) {
            const std::int32_t a = poly.corners[i].point;
            const std::int32_t b = poly.corners[(i + 1) % n].point;
            sides.emplace_back(std::min(a, b), std::max(a, b));
        }
    }
    std::sort(sides.begin(), sides.end());
    sides.erase(std::unique(sides.begin(), sides.end()), sides.end());

    std::vector<std::int32_t> parent(arr.points.size());
    std::iota(parent.begin(), parent.end(), 0);
    const auto find = [&parent](std::int32_t x) {
        while (parent[std::size_t(x)] != x) {
            parent[std::size_t(x)] = parent[std::size_t(parent[std::size_t(x)])];
            x = parent[std::size_t(x)];
        }

        return x;
    };
    bool changed = true;
    bool any = false;
    while (changed) {
        changed = false;
        for (const auto& [x, y] : sides) {
            const std::int32_t a = find(x);
            const std::int32_t b = find(y);
            if (a == b || !(seamPoint[std::size_t(a)] || seamPoint[std::size_t(b)])) {
                continue;
            }
            const Vec3& pa = arr.points[std::size_t(a)];
            const Vec3& pb = arr.points[std::size_t(b)];
            const double dx = pa[0] - pb[0];
            const double dy = pa[1] - pb[1];
            const double dz = pa[2] - pb[2];
            if (std::sqrt(dx * dx + dy * dy + dz * dz) >= threshold) {
                continue;
            }
            const bool keepA = seamPoint[std::size_t(a)] != seamPoint[std::size_t(b)] ? seamPoint[std::size_t(a)] != 0 : a < b;
            const std::int32_t root = keepA ? a : b;
            parent[std::size_t(keepA ? b : a)] = root;
            seamPoint[std::size_t(root)] = 1;
            changed = true;
            any = true;
        }
    }
    if (!any) {
        return;
    }

    for (OutPolygon& poly : polygons) {
        std::vector<OutCorner> out;
        for (OutCorner c : poly.corners) {
            c.point = find(c.point);
            if (!out.empty() && out.back().point == c.point) {
                out.back().seamMask = c.seamMask;
            } else {
                out.push_back(c);
            }
        }
        if (out.size() > 1 && out.back().point == out.front().point) {
            out.pop_back();
        }
        poly.corners = std::move(out);
    }
    polygons.erase(std::remove_if(polygons.begin(), polygons.end(), [](const OutPolygon& poly) {
                       return poly.corners.size() < 3;
                   }),
                   polygons.end());
}

} // namespace

bool
GeoBoolean::apply(const GeoDetailConstPtr& a,
                  const GeoDetailConstPtr& b,
                  const GeoBooleanParams& p,
                  GeoDetail* out,
                  std::string* error,
                  std::vector<std::string>* warnings,
                  std::vector<std::string>* notes)
{
    const auto fail = [error](std::string message) {
        if (error) {
            *error = std::move(message);
        }

        return false;
    };
    const auto warn = [warnings](std::string message) {
        if (warnings) {
            warnings->push_back(std::move(message));
        }
    };

    if (!a) {
        *out = GeoDetail();

        return true;
    }

    const bool seamMode = p.operation == eGeoBooleanOperationSeam;
    const bool detectMode = p.operation == eGeoBooleanOperationDetect;
    const bool resolveMode = p.operation == eGeoBooleanOperationResolve;
    const bool builds = !seamMode && !detectMode;

    const std::pair<bool, const std::string*> outputGroups[] = {
        { p.aInsideB, &p.aInsideBName },
        { p.aOutsideB, &p.aOutsideBName },
        { p.bInsideA, &p.bInsideAName },
        { p.bOutsideA, &p.bOutsideAName },
    };
    const std::pair<bool, const std::string*> seamGroups[] = {
        { p.aaSeams, &p.aaSeamsName },
        { p.bbSeams, &p.bbSeamsName },
        { p.abSeams, &p.abSeamsName },
    };
    const std::pair<bool, const std::string*> detectNames[] = {
        { p.axaPolygons, &p.axaPolygonsName },
        { p.axbPolygons, &p.axbPolygonsName },
        { p.axaList, &p.axaListName },
        { p.axbList, &p.axbListName },
    };
    const auto checkNames = [&](const auto& names) {
        for (const auto& [on, name] : names) {
            if (on && !geoIsValidAttribName(*name)) {
                return "\"" + *name + "\" is not a valid name.";
            }
        }

        return std::string();
    };
    std::string nameError;
    if (builds) {
        nameError = checkNames(outputGroups);
        if (nameError.empty()) {
            nameError = checkNames(seamGroups);
        }
    } else if (detectMode) {
        nameError = checkNames(detectNames);
    }
    if (!nameError.empty()) {
        return fail(nameError);
    }

    const GeoDetail& inputA = *a;
    const bool twoInputs = b != nullptr;
    GeoElementMask maskA;
    GeoElementMask maskB;
    std::string patternError;
    if (!geoSelectElements(inputA, eGeoAttribClassPrimitive, p.aGroup, &maskA, &patternError)) {
        return fail("A Group: " + patternError);
    }
    if (twoInputs) {
        if (!geoSelectElements(*b, eGeoAttribClassPrimitive, p.bGroup, &maskB, &patternError)) {
            return fail("B Group: " + patternError);
        }
    } else if (isBlank(p.bGroup)) {
        maskB = maskA;
    } else {
        if (!geoSelectElements(inputA, eGeoAttribClassPrimitive, p.bGroup, &maskB, &patternError)) {
            return fail("B Group: " + patternError);
        }
        if (isBlank(p.aGroup)) {
            for (std::size_t i = 0; i < maskA.size(); ++i) {
                if (i < maskB.size() && maskB[i]) {
                    maskA[i] = 0;
                }
            }
        }
    }

    GeoIndex passThrough = 0;
    const auto keepPolygons = [&passThrough](const GeoDetail& d, GeoElementMask& first, GeoElementMask* second) {
        const GeoIndexMap& prims = d.primitiveMap();
        const std::size_t n = std::size_t(std::max<GeoOffset>(prims.offsetSize(), 0));
        first.resize(n, 0);
        if (second) {
            second->resize(n, 0);
        }
        for (std::size_t off = 0; off < n; ++off) {
            const bool selected = first[off] || (second && (*second)[off]);
            const bool live = prims.isLive(GeoOffset(off));
            if (live && selected && d.primitiveType(GeoOffset(off)) == eGeoPrimitivePolygon) {
                continue;
            }
            if (live && selected) {
                ++passThrough;
            }
            first[off] = 0;
            if (second) {
                (*second)[off] = 0;
            }
        }
    };
    if (twoInputs) {
        keepPolygons(inputA, maskA, nullptr);
        keepPolygons(*b, maskB, nullptr);
    } else {
        keepPolygons(inputA, maskA, &maskB);
    }
    if (passThrough > 0 && notes) {
        notes->push_back(std::to_string(passThrough) + (seamMode || detectMode ? " selected primitives are not polygons and were skipped." : " primitives that are not polygons pass through unchanged."));
    }
    const bool bIsA = !twoInputs && maskA == maskB;
    // One set cut by itself must not meet a copy of itself.
    const bool singleOperand = bIsA && (seamMode || detectMode || resolveMode);

    GeoDetail merged;
    // Offsets in the merged detail of B's primitives, and back.
    std::vector<GeoOffset> bToMerged;
    std::vector<GeoOffset> mergedToB;
    if (twoInputs) {
        const GeoDetailConstPtr inputs[] = { a, b };
        merged = GeoMerge::merge(std::span<const GeoDetailConstPtr>(inputs, 2), warnings);
        const GeoOffset base = inputA.primitiveMap().offsetSize();
        if (merged.primitiveMap().offsetSize() != base + b->primitiveMap().size()) {
            return fail("The inputs could not be combined.");
        }
        bToMerged.assign(std::size_t(b->primitiveMap().offsetSize()), GeoIndexMap::kInvalidOffset);
        mergedToB.assign(std::size_t(merged.primitiveMap().offsetSize()), GeoIndexMap::kInvalidOffset);
        b->primitiveMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
            bToMerged[std::size_t(offset)] = base + GeoOffset(index);
            mergedToB[std::size_t(base + index)] = offset;
        });
    } else {
        merged = inputA;
    }

    const std::size_t mergedPrimCount = std::size_t(merged.primitiveMap().offsetSize());
    std::array<GeoElementMask, 2> operandMask = { GeoElementMask(mergedPrimCount, 0), GeoElementMask(mergedPrimCount, 0) };
    for (std::size_t off = 0; off < maskA.size() && off < mergedPrimCount; ++off) {
        operandMask[0][off] = maskA[off];
        if (!twoInputs) {
            operandMask[1][off] = maskB[off];
        }
    }
    if (twoInputs) {
        for (std::size_t off = 0; off < maskB.size(); ++off) {
            if (maskB[off] && bToMerged[off] >= 0) {
                operandMask[1][std::size_t(bToMerged[off])] = 1;
            }
        }
    }

    std::vector<GeoOffset> pointOffsets;
    merged.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        pointOffsets.push_back(offset);
    });
    GeoMeshArrangementInput input;
    {
        GeoMeshArrangementInput all = geoMeshArrangementInput(merged, "");
        input.positions = std::move(all.positions);
        // Both operands' triangles in operand then primitive order, so that every primitive's
        // output triangles of one operand stay contiguous.
        for (std::int32_t k = 0; k < (singleOperand ? 1 : 2); ++k) {
            for (const GeoMeshArrangementInput::Triangle& t : all.triangles) {
                if (inMask(operandMask[std::size_t(k)], t.primitive)) {
                    GeoMeshArrangementInput::Triangle copy = t;
                    copy.operand = k;
                    input.triangles.push_back(copy);
                }
            }
        }
    }

    const GeoMeshArrangement arr = geoMeshArrangement(input);
    if (arr.failedTriangles > 0) {
        warn(std::to_string(arr.failedTriangles) + " triangles could not be cut cleanly and were kept whole.");
    }

    std::vector<std::uint8_t> edgeClass(arr.edges.size(), 0);
    std::vector<char> seamPoint(arr.points.size(), 0);
    for (std::size_t e = 0; e < arr.edges.size(); ++e) {
        if (arr.edges[e].seam) {
            edgeClass[e] = seamClassOf(arr, arr.edges[e], bIsA);
            seamPoint[std::size_t(arr.edges[e].points[0])] = 1;
            seamPoint[std::size_t(arr.edges[e].points[1])] = 1;
        }
    }

    if (seamMode) {
        const std::uint8_t wanted = std::uint8_t((p.generateAASeams ? kSeamAA : 0) | (p.generateBBSeams ? kSeamBB : 0) | (p.generateABSeams ? kSeamAB : 0));
        *out = seamCurves(arr, edgeClass, wanted);

        return true;
    }

    if (detectMode) {
        // Pairs of primitives that cross: A with A, and A with B (merged offsets); with one input B's side is in the output too.
        std::map<GeoOffset, std::set<GeoOffset>> crossesA;
        std::map<GeoOffset, std::set<GeoOffset>> crossesB;
        std::vector<std::int32_t> sources;
        for (const GeoMeshArrangement::Edge& edge : arr.edges) {
            if (!edge.seam) {
                continue;
            }
            sources.clear();
            for (std::int32_t i = 0; i < edge.triangleCount; ++i) {
                sources.push_back(arr.triangles[std::size_t(arr.edgeTriangles[std::size_t(edge.firstTriangle + i)])].sourceTriangle);
            }
            std::sort(sources.begin(), sources.end());
            sources.erase(std::unique(sources.begin(), sources.end()), sources.end());
            for (std::size_t x = 0; x < sources.size(); ++x) {
                for (std::size_t y = x + 1; y < sources.size(); ++y) {
                    const GeoMeshArrangementInput::Triangle& sx = arr.sourceTriangles[std::size_t(sources[x])];
                    const GeoMeshArrangementInput::Triangle& sy = arr.sourceTriangles[std::size_t(sources[y])];
                    // Faces meeting along a shared edge touch without crossing.
                    if ((sx.operand == sy.operand && sx.primitive == sy.primitive) || sharedPoints(sx, sy) >= 2) {
                        continue;
                    }
                    if (sx.operand == 0 && sy.operand == 0) {
                        crossesA[sx.primitive].insert(sy.primitive);
                        crossesA[sy.primitive].insert(sx.primitive);
                    } else if (sx.operand != sy.operand) {
                        const GeoMeshArrangementInput::Triangle& inA = sx.operand == 0 ? sx : sy;
                        const GeoMeshArrangementInput::Triangle& inB = sx.operand == 0 ? sy : sx;
                        crossesB[inA.primitive].insert(inB.primitive);
                        if (!twoInputs) {
                            crossesB[inB.primitive].insert(inA.primitive);
                        }
                    }
                }
            }
        }

        GeoDetailBuilder builder(inputA);
        const GeoIndexMap& primsA = inputA.primitiveMap();
        const auto numberInB = [&](GeoOffset mergedPrim) {
            return twoInputs ? b->primitiveMap().indexFromOffset(mergedToB[std::size_t(mergedPrim)]) : primsA.indexFromOffset(mergedPrim);
        };
        const auto addGroup = [&](bool on, const std::string& name, const std::map<GeoOffset, std::set<GeoOffset>>& crosses) {
            if (!on) {
                return;
            }
            GeoElementGroup& group = builder.addGroup(eGeoAttribClassPrimitive, name);
            for (const auto& entry : crosses) {
                group.add(entry.first);
            }
        };
        const auto addList = [&](bool on, const std::string& name, const std::map<GeoOffset, std::set<GeoOffset>>& crosses, bool otherIsB) {
            if (!on) {
                return;
            }
            GeoAttribute& attribute = builder.addAttribute(eGeoAttribClassPrimitive, GeoAttributeDesc { name, eGeoStorageInt32, 1, eGeoTypeInfoNone, true });
            std::vector<std::int32_t> numbers;
            for (const auto& [prim, others] : crosses) {
                numbers.clear();
                for (GeoOffset other : others) {
                    numbers.push_back(std::int32_t(otherIsB ? numberInB(other) : primsA.indexFromOffset(other)));
                }
                attribute.setArray<std::int32_t>(std::size_t(prim), numbers);
            }
        };
        addGroup(p.axaPolygons, p.axaPolygonsName, crossesA);
        addGroup(p.axbPolygons, p.axbPolygonsName, crossesB);
        addList(p.axaList, p.axaListName, crossesA, false);
        addList(p.axbList, p.axbListName, crossesB, true);
        *out = builder.finish();

        return true;
    }

    const GeoWindingLabels labels = resolveMode ? GeoWindingLabels() : geoWindingLabels(arr);

    const bool surface[2] = { p.aTreatAs == eGeoBooleanTreatAsSurface, p.bTreatAs == eGeoBooleanTreatAsSurface };
    const bool resolve[2] = { p.aResolveSelfIntersections, p.bResolveSelfIntersections };

    const auto edgeDirection = [&arr](std::int32_t t, int c) {
        const std::int32_t e = arr.triangleEdges[std::size_t(t)][std::size_t(c)];

        return arr.triangles[std::size_t(t)].points[std::size_t(c)] == arr.edges[std::size_t(e)].points[0] ? 1 : -1;
    };
    for (int k = 0; k < 2; ++k) {
        if (resolveMode || surface[k] || (k == 1 && bIsA)) {
            continue;
        }
        std::vector<std::int32_t> balance(arr.edges.size(), 0);
        for (std::size_t t = 0; t < arr.triangles.size(); ++t) {
            if (arr.triangles[t].operand != k) {
                continue;
            }
            for (int c = 0; c < 3; ++c) {
                const std::int32_t e = arr.triangleEdges[t][std::size_t(c)];
                if (e >= 0) {
                    balance[std::size_t(e)] += edgeDirection(std::int32_t(t), c);
                }
            }
        }
        const GeoDetail& source = (k == 1 && twoInputs) ? *b : inputA;
        GeoElementMask bad(std::size_t(source.primitiveMap().offsetSize()), 0);
        bool any = false;
        for (std::size_t t = 0; t < arr.triangles.size(); ++t) {
            const GeoMeshArrangement::Triangle& tri = arr.triangles[t];
            if (tri.operand != k) {
                continue;
            }
            for (int c = 0; c < 3; ++c) {
                const std::int32_t e = arr.triangleEdges[t][std::size_t(c)];
                if (e < 0 || balance[std::size_t(e)] == 0) {
                    continue;
                }
                const GeoOffset prim = (k == 1 && twoInputs) ? mergedToB[std::size_t(tri.primitive)] : tri.primitive;
                if (prim >= 0 && std::size_t(prim) < bad.size()) {
                    bad[std::size_t(prim)] = 1;
                    any = true;
                }
            }
        }
        if (any) {
            warn(std::string(k == 0 ? "A" : "B") + " is not a closed, consistently wound solid. Problem primitives: " + geoEncodePattern(source, eGeoAttribClassPrimitive, bad));
        }
    }

    const bool custom = p.operation == eGeoBooleanOperationCustom;
    const int depthMin[2] = { p.aDepthMin, p.bDepthMin };
    const int depthMax[2] = { p.aDepthMax, p.bDepthMax };
    const auto winding = [&labels](std::int32_t cell, int j) {
        return labels.cellWindings[std::size_t(cell)][std::size_t(j)];
    };
    // Whether a cell counts as inside operand j: inside the solid for the boolean operations, in
    // the depth range for Custom. Surfaces enclose nothing.
    const auto state = [&](std::int32_t cell, int j) {
        const int w = surface[j] ? 0 : winding(cell, j);
        if (custom) {
            return w >= depthMin[j] && w <= depthMax[j];
        }

        return !surface[j] && w >= 1;
    };

    std::vector<PieceRule> rules;
    switch (p.operation) {
    case eGeoBooleanOperationUnion:
        rules = { ruleUnion };
        break;
    case eGeoBooleanOperationIntersect:
        rules = { ruleIntersect };
        break;
    case eGeoBooleanOperationSubtract:
        if (p.subtract == eGeoBooleanSubtractAMinusB) {
            rules = { ruleAMinusB };
        } else if (p.subtract == eGeoBooleanSubtractBMinusA) {
            rules = { ruleBMinusA };
        } else {
            rules = { ruleAMinusB, ruleBMinusA };
        }
        break;
    case eGeoBooleanOperationShatter:
        if (p.shatter == eGeoBooleanShatterAPieces) {
            rules = { ruleAMinusB, ruleIntersect };
        } else if (p.shatter == eGeoBooleanShatterBPieces) {
            rules = { ruleBMinusA, ruleIntersect };
        } else {
            rules = { ruleAMinusB, ruleIntersect, ruleBMinusA };
        }
        break;
    default:
        switch (p.outputPiecesMatching) {
        case eGeoBooleanPiecesMatchingA:
            rules = { ruleOnlyA };
            break;
        case eGeoBooleanPiecesMatchingB:
            rules = { ruleOnlyB };
            break;
        case eGeoBooleanPiecesMatchingExactlyOne:
            rules = { ruleExactlyOne };
            break;
        default:
            rules = { ruleIntersect };
            break;
        }
        break;
    }

    const bool piecePerCell = custom && !p.mergeAdjacentPieces;
    std::vector<std::int32_t> pieceOfCell;
    if (piecePerCell) {
        pieceOfCell.assign(std::size_t(labels.cellCount), -1);
        std::int32_t pieces = 0;
        for (std::int32_t c = 0; c < labels.cellCount; ++c) {
            if (rules[0](state(c, 0), state(c, 1))) {
                pieceOfCell[std::size_t(c)] = pieces++;
            }
        }
    }

    std::vector<Emission> emissions;
    for (std::size_t ti = 0; ti < arr.triangles.size(); ++ti) {
        const std::int32_t t = std::int32_t(ti);
        const GeoMeshArrangement::Triangle& tri = arr.triangles[ti];
        if (tri.operand != 0 && tri.operand != 1) {
            continue;
        }
        const int k = tri.operand;
        const int o = 1 - k;
        if (resolveMode) {
            Emission e;
            e.triangle = t;
            emissions.push_back(e);
            continue;
        }
        const std::int32_t front = labels.triangleCells[ti][0];
        const std::int32_t back = labels.triangleCells[ti][1];
        if (front < 0 || back < 0) {
            continue;
        }

        std::uint8_t groups = 0;
        const bool otherAround = !surface[o] && winding(front, o) >= 1 && winding(back, o) >= 1;
        const bool otherAway = surface[o] || (winding(front, o) < 1 && winding(back, o) < 1);
        if (k == 0) {
            groups = std::uint8_t((otherAround ? kGroupAInsideB : 0) | (otherAway ? kGroupAOutsideB : 0));
        } else {
            groups = std::uint8_t((otherAround ? kGroupBInsideA : 0) | (otherAway ? kGroupBOutsideA : 0));
        }
        const auto emit = [&](std::int32_t piece, bool flip) {
            Emission e;
            e.piece = piece;
            e.triangle = t;
            e.flip = flip;
            e.groups = groups;
            emissions.push_back(e);
        };
        const auto rule = [k](PieceRule r, bool own, bool other) {
            return k == 0 ? r(own, other) : r(other, own);
        };

        if (piecePerCell) {
            const std::int32_t pf = pieceOfCell[std::size_t(front)];
            const std::int32_t pb = pieceOfCell[std::size_t(back)];
            if (surface[k]) {
                if (pf >= 0 && pf == pb) {
                    emit(pf, false);
                }
            } else if (pf != pb) {
                if (pf >= 0) {
                    emit(pf, true);
                }
                if (pb >= 0) {
                    emit(pb, false);
                }
            }
            continue;
        }

        for (std::size_t i = 0; i < rules.size(); ++i) {
            const PieceRule r = rules[i];
            if (surface[k]) {
                bool keep;
                if (custom) {
                    keep = r(state(front, 0), state(front, 1)) && r(state(back, 0), state(back, 1));
                } else {
                    const bool other = state(front, o) && state(back, o);
                    keep = rule(r, true, other) != rule(r, false, other);
                }
                if (keep) {
                    emit(std::int32_t(i), false);
                }
                continue;
            }
            // Without resolving, a solid's own faces bound it whatever else of it overlaps them.
            const bool ownByFace = !custom && !resolve[k];
            const bool ownFront = ownByFace ? false : state(front, k);
            const bool ownBack = ownByFace ? true : state(back, k);
            const bool inFront = rule(r, ownFront, state(front, o));
            const bool inBack = rule(r, ownBack, state(back, o));
            if (inFront != inBack) {
                emit(std::int32_t(i), inFront);
            }
        }
    }

    // Coincident faces of a sheet would come out more than once: keep one patch per sheet.
    if (!resolveMode) {
        const std::int64_t sheetCount = std::max<std::int64_t>(labels.sheetCount, 1);
        const std::int64_t patchCount = std::max<std::int64_t>(arr.patchCount, 1);
        std::unordered_map<std::int64_t, std::int64_t> best;
        const auto keyOf = [&](const Emission& e) {
            return std::int64_t(e.piece) * sheetCount + labels.triangleSheets[std::size_t(e.triangle)];
        };
        const auto rankOf = [&](const Emission& e) {
            return std::int64_t(arr.triangles[std::size_t(e.triangle)].operand) * patchCount + arr.patches[std::size_t(e.triangle)];
        };
        for (const Emission& e : emissions) {
            const auto [it, inserted] = best.try_emplace(keyOf(e), rankOf(e));
            if (!inserted) {
                it->second = std::min(it->second, rankOf(e));
            }
        }
        emissions.erase(std::remove_if(emissions.begin(), emissions.end(), [&](const Emission& e) {
                            return best[keyOf(e)] != rankOf(e);
                        }),
                        emissions.end());
    }
    std::sort(emissions.begin(), emissions.end(), [](const Emission& x, const Emission& y) {
        if (x.piece != y.piece) {
            return x.piece < y.piece;
        }

        return x.triangle < y.triangle;
    });

    std::map<std::pair<std::int32_t, GeoOffset>, std::int32_t> primTriangleCount;
    std::vector<std::int32_t> sourceUse(arr.sourceTriangles.size(), 0);
    for (const GeoMeshArrangement::Triangle& tri : arr.triangles) {
        ++primTriangleCount[{ tri.operand, tri.primitive }];
        ++sourceUse[std::size_t(tri.sourceTriangle)];
    }

    std::vector<OutPolygon> polygons;
    const auto emitTriangle = [&](const Emission& e) {
        const GeoMeshArrangement::Triangle& tri = arr.triangles[std::size_t(e.triangle)];
        OutPolygon poly;
        poly.piece = e.piece;
        poly.sourcePrimitive = tri.primitive;
        poly.flip = e.flip;
        poly.groups = e.groups;
        const int order[3] = { 0, e.flip ? 2 : 1, e.flip ? 1 : 2 };
        for (int c : order) {
            OutCorner corner;
            corner.point = tri.points[std::size_t(c)];
            corner.triangle = e.triangle;
            corner.corner = c;
            poly.corners.push_back(corner);
        }
        polygons.push_back(std::move(poly));
    };

    const auto emitUnchanged = [&](std::span<const Emission> run) {
        const GeoMeshArrangement::Triangle& first = arr.triangles[std::size_t(run[0].triangle)];
        const auto count = primTriangleCount.find({ first.operand, first.primitive });
        if (count == primTriangleCount.end() || std::size_t(count->second) != run.size()) {
            return false;
        }
        std::unordered_map<GeoOffset, std::pair<std::int32_t, int>> cornerOfVertex;
        for (const Emission& e : run) {
            const GeoMeshArrangement::Triangle& tri = arr.triangles[std::size_t(e.triangle)];
            if (e.flip != run[0].flip || e.groups != run[0].groups || sourceUse[std::size_t(tri.sourceTriangle)] != 1 || !hasIdentityWeights(tri)) {
                return false;
            }
            const GeoMeshArrangementInput::Triangle& src = arr.sourceTriangles[std::size_t(tri.sourceTriangle)];
            for (int c = 0; c < 3; ++c) {
                cornerOfVertex[src.vertices[std::size_t(c)]] = { e.triangle, c };
            }
        }
        const GeoVertexRange range = merged.primitiveVertices(first.primitive);
        OutPolygon poly;
        poly.piece = run[0].piece;
        poly.sourcePrimitive = first.primitive;
        poly.flip = run[0].flip;
        poly.groups = run[0].groups;
        for (GeoOffset i = 0; i < range.count; ++i) {
            const GeoOffset v = range.start + (poly.flip ? range.count - 1 - i : i);
            const auto found = cornerOfVertex.find(v);
            if (found == cornerOfVertex.end()) {
                return false;
            }
            OutCorner corner;
            corner.triangle = found->second.first;
            corner.corner = found->second.second;
            corner.point = arr.triangles[std::size_t(corner.triangle)].points[std::size_t(corner.corner)];
            corner.sourceVertex = v;
            poly.corners.push_back(corner);
        }
        polygons.push_back(std::move(poly));

        return true;
    };

    std::vector<std::int32_t> edgeUse(arr.edges.size(), 0);
    // Joins the coplanar triangles of a run that share an edge nothing else uses into polygons,
    // falling back to triangles wherever a region's outline is not one simple loop.
    const auto emitMerged = [&](std::span<const Emission> run) {
        const std::size_t n = run.size();
        std::vector<Vec3> normals(n);
        std::unordered_map<std::int32_t, std::vector<std::size_t>> trianglesOfEdge;
        for (std::size_t i = 0; i < n; ++i) {
            normals[i] = unitNormal(arr, run[i].triangle, run[i].flip);
            for (int c = 0; c < 3; ++c) {
                trianglesOfEdge[arr.triangleEdges[std::size_t(run[i].triangle)][std::size_t(c)]].push_back(i);
            }
        }
        GeoDisjointSets<std::size_t> regions(n);
        std::vector<char> inner(arr.edges.size(), 0);
        std::vector<std::int32_t> innerEdges;
        for (const auto& [e, users] : trianglesOfEdge) {
            if (e < 0 || users.size() != 2 || edgeUse[std::size_t(e)] != 2) {
                continue;
            }
            const Emission& x = run[users[0]];
            const Emission& y = run[users[1]];
            const Vec3& nx = normals[users[0]];
            const Vec3& ny = normals[users[1]];
            if (x.flip != y.flip || x.groups != y.groups || nx[0] * ny[0] + nx[1] * ny[1] + nx[2] * ny[2] < 1. - 1e-6) {
                continue;
            }
            regions.unite(users[0], users[1]);
            inner[std::size_t(e)] = 1;
            innerEdges.push_back(e);
        }
        std::map<std::size_t, std::vector<std::size_t>> members;
        for (std::size_t i = 0; i < n; ++i) {
            members[regions.find(i)].push_back(i);
        }
        for (const auto& [root, region] : members) {
            if (region.size() == 1) {
                emitTriangle(run[region[0]]);
                continue;
            }
            struct Next {
                std::int32_t to;
                std::int32_t triangle;
                int corner;
            };
            std::map<std::int32_t, Next> next;
            bool simple = true;
            for (std::size_t i : region) {
                const Emission& e = run[i];
                const GeoMeshArrangement::Triangle& tri = arr.triangles[std::size_t(e.triangle)];
                const int order[3] = { 0, e.flip ? 2 : 1, e.flip ? 1 : 2 };
                for (int s = 0; s < 3 && simple; ++s) {
                    const int ca = order[s];
                    const int cb = order[(s + 1) % 3];
                    const std::int32_t edge = arr.triangleEdges[std::size_t(e.triangle)][std::size_t(sideBetween(ca, cb))];
                    if (edge >= 0 && inner[std::size_t(edge)]) {
                        continue;
                    }
                    const Next step = { tri.points[std::size_t(cb)], e.triangle, ca };
                    simple = next.try_emplace(tri.points[std::size_t(ca)], step).second;
                }
            }
            std::vector<OutCorner> loop;
            if (simple && next.size() >= 3) {
                const std::int32_t start = next.begin()->first;
                std::int32_t at = start;
                do {
                    const auto found = next.find(at);
                    if (found == next.end() || loop.size() > next.size()) {
                        simple = false;
                        break;
                    }
                    OutCorner corner;
                    corner.point = at;
                    corner.triangle = found->second.triangle;
                    corner.corner = found->second.corner;
                    loop.push_back(corner);
                    at = found->second.to;
                } while (at != start);
                simple = simple && loop.size() == next.size();
            } else {
                simple = false;
            }
            if (!simple) {
                for (std::size_t i : region) {
                    emitTriangle(run[i]);
                }
                continue;
            }
            const Emission& e = run[region[0]];
            OutPolygon poly;
            poly.piece = e.piece;
            poly.sourcePrimitive = arr.triangles[std::size_t(e.triangle)].primitive;
            poly.flip = e.flip;
            poly.groups = e.groups;
            poly.corners = std::move(loop);
            polygons.push_back(std::move(poly));
        }
        for (std::int32_t e : innerEdges) {
            inner[std::size_t(e)] = 0;
        }
    };

    for (std::size_t i = 0; i < emissions.size();) {
        std::size_t pieceEnd = i;
        while (pieceEnd < emissions.size() && emissions[pieceEnd].piece == emissions[i].piece) {
            ++pieceEnd;
        }
        for (std::size_t j = i; j < pieceEnd; ++j) {
            for (std::int32_t e : arr.triangleEdges[std::size_t(emissions[j].triangle)]) {
                if (e >= 0) {
                    ++edgeUse[std::size_t(e)];
                }
            }
        }
        for (std::size_t r = i; r < pieceEnd;) {
            const GeoMeshArrangement::Triangle& head = arr.triangles[std::size_t(emissions[r].triangle)];
            std::size_t runEnd = r;
            while (runEnd < pieceEnd) {
                const GeoMeshArrangement::Triangle& tri = arr.triangles[std::size_t(emissions[runEnd].triangle)];
                if (tri.operand != head.operand || tri.primitive != head.primitive) {
                    break;
                }
                ++runEnd;
            }
            const std::span<const Emission> run(emissions.data() + r, runEnd - r);
            if (p.detriangulate == eGeoBooleanDetriangulateNone || !emitUnchanged(run)) {
                if (p.detriangulate == eGeoBooleanDetriangulateAll) {
                    emitMerged(run);
                } else {
                    for (const Emission& e : run) {
                        emitTriangle(e);
                    }
                }
            }
            r = runEnd;
        }
        for (std::size_t j = i; j < pieceEnd; ++j) {
            for (std::int32_t e : arr.triangleEdges[std::size_t(emissions[j].triangle)]) {
                if (e >= 0) {
                    --edgeUse[std::size_t(e)];
                }
            }
        }
        i = pieceEnd;
    }

    std::unordered_map<std::uint64_t, std::uint8_t> seamSides;
    for (std::size_t e = 0; e < arr.edges.size(); ++e) {
        if (edgeClass[e] != 0) {
            seamSides.emplace(pairKey(arr.edges[e].points[0], arr.edges[e].points[1]), edgeClass[e]);
        }
    }
    if (!seamSides.empty()) {
        for (OutPolygon& poly : polygons) {
            const std::size_t n = poly.corners.size();
            for (std::size_t i = 0; i < n; ++i) {
                const auto found = seamSides.find(pairKey(poly.corners[i].point, poly.corners[(i + 1) % n].point));
                if (found != seamSides.end()) {
                    poly.corners[i].seamMask = found->second;
                }
            }
        }
    }
    if (!resolveMode) {
        if (p.assumeSeamPolygonsAreFlat) {
            dropInlineSeamPoints(arr, seamPoint, polygons);
        }
        if (p.collapseTinySeamAdjacentEdges && p.edgeLengthThreshold > 0.) {
            collapseTinySeamSides(arr, seamPoint, p.edgeLengthThreshold, polygons);
        }
    }
    const bool splitSeamPoints = p.uniquePointsAlongSeams && !resolveMode;

    struct NewPoint {
        std::int32_t point;
        std::int32_t triangle;
        int corner;
        bool flip;
    };
    std::vector<NewPoint> newPoints;
    std::vector<std::int32_t> pointSlot(arr.points.size(), -1);
    std::vector<std::int32_t> pointSlotPiece(arr.points.size(), -1);
    // With split seam points, a seam point has one copy per patch that reaches it.
    std::map<std::pair<std::int32_t, std::int32_t>, std::int32_t> patchSlot;
    std::int32_t patchSlotPiece = -1;
    std::vector<std::int32_t> vertexCounts;
    std::vector<GeoOffset> polygonPoints;
    for (const OutPolygon& poly : polygons) {
        vertexCounts.push_back(std::int32_t(poly.corners.size()));
        if (poly.piece != patchSlotPiece) {
            patchSlot.clear();
            patchSlotPiece = poly.piece;
        }
        const std::int32_t patch = arr.patches[std::size_t(poly.corners[0].triangle)];
        for (const OutCorner& c : poly.corners) {
            const std::size_t pt = std::size_t(c.point);
            if (splitSeamPoints && seamPoint[pt]) {
                const auto [it, inserted] = patchSlot.try_emplace(std::make_pair(c.point, patch), std::int32_t(newPoints.size()));
                if (inserted) {
                    newPoints.push_back({ c.point, c.triangle, c.corner, poly.flip });
                }
                polygonPoints.push_back(it->second);
                continue;
            }
            if (pointSlotPiece[pt] != poly.piece) {
                pointSlotPiece[pt] = poly.piece;
                pointSlot[pt] = std::int32_t(newPoints.size());
                newPoints.push_back({ c.point, c.triangle, c.corner, poly.flip });
            }
            polygonPoints.push_back(pointSlot[pt]);
        }
    }

    GeoDetailBuilder builder(merged);
    const GeoOffset firstPoint = newPoints.empty() ? 0 : builder.appendPoints(GeoIndex(newPoints.size()));
    for (std::size_t i = 0; i < newPoints.size(); ++i) {
        const Vec3& pos = arr.points[std::size_t(newPoints[i].point)];
        builder.setPointPosition(firstPoint + GeoOffset(i), pos[0], pos[1], pos[2]);
    }
    for (GeoOffset& pt : polygonPoints) {
        pt += firstPoint;
    }
    const GeoOffset firstPrim = polygons.empty() ? 0 : builder.appendPrimitives(eGeoPrimitivePolygon, vertexCounts, polygonPoints);
    std::vector<GeoOffset> firstVertex(polygons.size());
    for (std::size_t i = 0; i < polygons.size(); ++i) {
        firstVertex[i] = builder.detail().primitiveVertices(firstPrim + GeoOffset(i)).start;
    }

    const auto sourceOf = [&arr](std::int32_t t) -> const GeoMeshArrangementInput::Triangle& {
        return arr.sourceTriangles[std::size_t(arr.triangles[std::size_t(t)].sourceTriangle)];
    };
    const auto sourcePoints = [&](std::int32_t t) {
        const GeoMeshArrangementInput::Triangle& src = sourceOf(t);
        std::array<GeoOffset, 3> pts;
        for (int c = 0; c < 3; ++c) {
            pts[std::size_t(c)] = pointOffsets[std::size_t(src.points[std::size_t(c)])];
        }

        return pts;
    };
    const auto weightsOf = [&arr](std::int32_t t, int corner) {
        const std::array<double, 3>& w = arr.triangles[std::size_t(t)].weights[std::size_t(corner)];

        return std::span<const double>(w.data(), 3);
    };

    for (std::size_t ai = 0; ai < merged.attributeCount(eGeoAttribClassPoint); ++ai) {
        const GeoAttribute& src = merged.attribute(eGeoAttribClassPoint, ai);
        if (src.name() == GeoDetail::kPositionName) {
            continue;
        }
        GeoAttribute* dst = builder.attributeForWriting(eGeoAttribClassPoint, src.name());
        if (!dst) {
            continue;
        }
        for (std::size_t i = 0; i < newPoints.size(); ++i) {
            const NewPoint& np = newPoints[i];
            const std::array<GeoOffset, 3> pts = sourcePoints(np.triangle);
            const std::size_t offset = std::size_t(firstPoint + GeoOffset(i));
            geoBlendElement(*dst, offset, src, pts, weightsOf(np.triangle, np.corner));
            if (np.flip) {
                negateIfNormal(*dst, offset);
            }
        }
    }
    for (const std::string& name : merged.groupNames(eGeoAttribClassPoint)) {
        const GeoElementGroup* group = merged.findGroup(eGeoAttribClassPoint, name);
        GeoElementGroup* written = builder.groupForWriting(eGeoAttribClassPoint, name);
        if (!group || !written) {
            continue;
        }
        for (std::size_t i = 0; i < newPoints.size(); ++i) {
            const NewPoint& np = newPoints[i];
            const std::span<const double> w = weightsOf(np.triangle, np.corner);
            for (int c = 0; c < 3; ++c) {
                if (w[std::size_t(c)] == 1. && group->contains(sourcePoints(np.triangle)[std::size_t(c)])) {
                    written->add(firstPoint + GeoOffset(i));
                }
            }
        }
    }

    for (std::size_t ai = 0; ai < merged.attributeCount(eGeoAttribClassVertex); ++ai) {
        const GeoAttribute& src = merged.attribute(eGeoAttribClassVertex, ai);
        GeoAttribute* dst = builder.attributeForWriting(eGeoAttribClassVertex, src.name());
        if (!dst) {
            continue;
        }
        for (std::size_t i = 0; i < polygons.size(); ++i) {
            const OutPolygon& poly = polygons[i];
            for (std::size_t c = 0; c < poly.corners.size(); ++c) {
                const OutCorner& corner = poly.corners[c];
                const std::size_t offset = std::size_t(firstVertex[i] + GeoOffset(c));
                if (corner.sourceVertex >= 0) {
                    geoCopyElement(*dst, offset, src, std::size_t(corner.sourceVertex));
                } else {
                    const std::array<GeoOffset, 3>& vertices = sourceOf(corner.triangle).vertices;
                    geoBlendElement(*dst, offset, src, vertices, weightsOf(corner.triangle, corner.corner));
                }
                if (poly.flip) {
                    negateIfNormal(*dst, offset);
                }
            }
        }
    }

    for (std::size_t ai = 0; ai < merged.attributeCount(eGeoAttribClassPrimitive); ++ai) {
        const GeoAttribute& src = merged.attribute(eGeoAttribClassPrimitive, ai);
        GeoAttribute* dst = builder.attributeForWriting(eGeoAttribClassPrimitive, src.name());
        if (!dst) {
            continue;
        }
        for (std::size_t i = 0; i < polygons.size(); ++i) {
            const std::size_t offset = std::size_t(firstPrim + GeoOffset(i));
            geoCopyElement(*dst, offset, src, std::size_t(polygons[i].sourcePrimitive));
            if (polygons[i].flip) {
                negateIfNormal(*dst, offset);
            }
        }
    }
    for (const std::string& name : merged.groupNames(eGeoAttribClassPrimitive)) {
        const GeoElementGroup* group = merged.findGroup(eGeoAttribClassPrimitive, name);
        GeoElementGroup* written = builder.groupForWriting(eGeoAttribClassPrimitive, name);
        if (!group || !written) {
            continue;
        }
        for (std::size_t i = 0; i < polygons.size(); ++i) {
            if (group->contains(polygons[i].sourcePrimitive)) {
                written->add(firstPrim + GeoOffset(i));
            }
        }
    }

    const std::uint8_t outputGroupBits[] = { kGroupAInsideB, kGroupAOutsideB, kGroupBInsideA, kGroupBOutsideA };
    for (std::size_t g = 0; g < 4; ++g) {
        if (!outputGroups[g].first) {
            continue;
        }
        GeoElementGroup& group = builder.addGroup(eGeoAttribClassPrimitive, *outputGroups[g].second);
        for (std::size_t i = 0; i < polygons.size(); ++i) {
            if (polygons[i].groups & outputGroupBits[g]) {
                group.add(firstPrim + GeoOffset(i));
            }
        }
    }

    const std::pair<bool, const std::string*> seamEdgeGroups[] = {
        { p.aaSeams, &p.aaSeamsName },
        { p.bbSeams, &p.bbSeamsName },
        { p.abSeams, &p.abSeamsName },
    };
    const std::uint8_t seamEdgeBits[] = { kSeamAA, kSeamBB, kSeamAB };
    for (std::size_t g = 0; g < 3; ++g) {
        if (!seamEdgeGroups[g].first) {
            continue;
        }
        std::vector<GeoEdge> edges;
        std::size_t base = 0;
        for (const OutPolygon& poly : polygons) {
            const std::size_t n = poly.corners.size();
            for (std::size_t i = 0; i < n; ++i) {
                if (poly.corners[i].seamMask & seamEdgeBits[g]) {
                    edges.emplace_back(polygonPoints[base + i], polygonPoints[base + (i + 1) % n]);
                }
            }
            base += n;
        }
        builder.addEdgeGroup(*seamEdgeGroups[g].second).add(edges);
    }

    std::vector<GeoOffset> consumed;
    for (std::size_t off = 0; off < mergedPrimCount; ++off) {
        if (operandMask[0][off] || operandMask[1][off]) {
            consumed.push_back(GeoOffset(off));
        }
    }
    builder.deletePrimitives(consumed, true);
    builder.defragment();
    *out = builder.finish();

    return true;
}

GeoBoolean::GeoBoolean(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoBoolean::~GeoBoolean()
{
}

const NodeSpec*
GeoBoolean::nodeSpec() const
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

template <typename E>
E
choiceAt(const KnobChoiceWPtr& knob,
         E fallback,
         E last,
         double time,
         ViewSpec view)
{
    return (E)std::clamp(valueAt<int>(knob, (int)fallback, time, view), 0, (int)last);
}

} // namespace

void
GeoBoolean::initializeKnobs()
{
    KnobPagePtr page;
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
    const auto addInt = [&](const QString& label, const char* name, const QString& hint, int def) {
        KnobIntPtr k = createKnob<KnobInt>(label.toStdString());
        k->setName(name);
        k->setHintToolTip(hint.toStdString());
        k->setDefaultValue(def);
        k->setAnimationEnabled(false);
        parent.addKnob(k);

        return k;
    };

    const std::vector<ChoiceOption> treatAs = {
        option("solid", tr("Solid"), tr("A closed volume: its polygons bound the space inside it.")),
        option("surface", tr("Surface"), tr("A sheet with no inside: it is cut by the other set, never filled or capped.")),
    };

    page = createKnob<KnobPage>(tr("Boolean").toStdString());
    parent = page;
    GeoAttribOps::geoOpsAddSeparator(this, page, "aSeparator", tr("A"));
    _aGroup = addString(tr("A Group"), kGeoBooleanParamAGroup,
                        tr("The primitives of A to operate on, as a primitive group pattern. Empty for every primitive. "
                           "Without a B input, B Group picks the other set from A: an empty A Group then takes every "
                           "primitive B Group does not, and with both empty A operates on itself."),
                        "");
    _aTreatAs = addChoice(tr("A Treat As"), kGeoBooleanParamATreatAs, tr("Whether A encloses a volume or is an open sheet."), treatAs);
    _aResolveSelfIntersections = addBool(tr("A Resolve Self-Intersections"), kGeoBooleanParamAResolveSelfIntersections,
                                         tr("Treats the space A overlaps itself in as inside A once, removing the faces "
                                            "buried inside A. Off keeps every face of A that the operation keeps."),
                                         true);

    GeoAttribOps::geoOpsAddSeparator(this, page, "bSeparator", tr("B"));
    _bGroup = addString(tr("B Group"), kGeoBooleanParamBGroup,
                        tr("The primitives of B to operate on, as a primitive group pattern. Empty for every primitive. "
                           "Without a B input the pattern picks primitives of A."),
                        "");
    _bTreatAs = addChoice(tr("B Treat As"), kGeoBooleanParamBTreatAs, tr("Whether B encloses a volume or is an open sheet."), treatAs);
    _bResolveSelfIntersections = addBool(tr("B Resolve Self-Intersections"), kGeoBooleanParamBResolveSelfIntersections,
                                         tr("Treats the space B overlaps itself in as inside B once, removing the faces "
                                            "buried inside B. Off keeps every face of B that the operation keeps."),
                                         true);

    GeoAttribOps::geoOpsAddSeparator(this, page, "operationSeparator");
    _operation = addChoice(tr("Operation"), kGeoBooleanParamOperation, tr("What to build from A and B."),
                           { option("union", tr("Union"), tr("The space inside A or B.")),
                             option("intersect", tr("Intersect"), tr("The space inside both A and B.")),
                             option("subtract", tr("Subtract"), tr("The space inside one set and outside the other.")),
                             option("shatter", tr("Shatter"), tr("Separate closed pieces where A and B cut each other.")),
                             option("custom", tr("Custom"), tr("The space whose depth inside A and B lies in the depth ranges.")),
                             option("seam", tr("Seam"), tr("Only the curves where the sets cross.")),
                             option("detect", tr("Detect"), tr("Groups of the polygons that cross, without changing them.")),
                             option("resolve", tr("Resolve"), tr("Cuts the polygons where they cross and keeps them all.")) });
    _subtract = addChoice(tr("Subtract"), kGeoBooleanParamSubtract, tr("Which set is removed from which."),
                          { option("aMinusB", tr("A Minus B")), option("bMinusA", tr("B Minus A")),
                            option("both", tr("Both"), tr("A minus B and B minus A, as separate pieces.")) });
    _shatter = addChoice(tr("Shatter"), kGeoBooleanParamShatter, tr("Which set's pieces to output."),
                         { option("aPieces", tr("A Pieces"), tr("A minus B, and A and B overlapping.")),
                           option("bPieces", tr("B Pieces"), tr("B minus A, and A and B overlapping.")),
                           option("both", tr("Both"), tr("A minus B, the overlap and B minus A.")) });

    const KnobGroupPtr depthMatchingGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Depth Matching"), "depthMatching", true);
    _depthMatchingGroup = depthMatchingGroup;
    parent = depthMatchingGroup;
    _aDepthMin = addInt(tr("A Depth Min"), kGeoBooleanParamADepthMin,
                        tr("The least number of times a point must lie inside A to count as matching A."), 1);
    _aDepthMax = addInt(tr("A Depth Max"), kGeoBooleanParamADepthMax,
                        tr("The most number of times a point may lie inside A to count as matching A."), 1000);
    _bDepthMin = addInt(tr("B Depth Min"), kGeoBooleanParamBDepthMin,
                        tr("The least number of times a point must lie inside B to count as matching B."), 1);
    _bDepthMax = addInt(tr("B Depth Max"), kGeoBooleanParamBDepthMax,
                        tr("The most number of times a point may lie inside B to count as matching B."), 1000);
    _outputPiecesMatching = addChoice(tr("Output Pieces Matching"), kGeoBooleanParamOutputPiecesMatching,
                                      tr("Which depth ranges the output space must match."),
                                      { option("both", tr("Both"), tr("Matching A and matching B.")),
                                        option("a", tr("A"), tr("Matching A.")),
                                        option("b", tr("B"), tr("Matching B.")),
                                        option("exactlyOne", tr("Exactly One"), tr("Matching A or B but not both.")) });
    _mergeAdjacentPieces = addBool(tr("Merge Adjacent Pieces"), kGeoBooleanParamMergeAdjacentPieces,
                                   tr("Matching regions that touch become one piece. Off keeps every region a closed "
                                      "piece of its own."),
                                   true);

    const KnobGroupPtr seamCurvesGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Seam Curves"), "seamCurves", true);
    _seamCurvesGroup = seamCurvesGroup;
    parent = seamCurvesGroup;
    _generateAASeams = addBool(tr("Generate A-A Seams"), kGeoBooleanParamGenerateAASeams, tr("Outputs the curves where A crosses itself."), true);
    _generateBBSeams = addBool(tr("Generate B-B Seams"), kGeoBooleanParamGenerateBBSeams, tr("Outputs the curves where B crosses itself."), true);
    _generateABSeams = addBool(tr("Generate A-B Seams"), kGeoBooleanParamGenerateABSeams, tr("Outputs the curves where A and B cross."), true);

    const KnobGroupPtr detectGroupsGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Detect Groups"), "detectGroups", true);
    _detectGroupsGroup = detectGroupsGroup;
    parent = detectGroupsGroup;
    _axaPolygons = addBool(tr("AxA Polygons"), kGeoBooleanParamAxAPolygons, tr("Groups the polygons of A that cross A."), true);
    _axaPolygonsName = addString(tr("AxA Polygons Name"), kGeoBooleanParamAxAPolygonsName, tr("The name of the AxA Polygons group."), "axapolys");
    _axbPolygons = addBool(tr("AxB Polygons"), kGeoBooleanParamAxBPolygons, tr("Groups the polygons of A and B that cross each other. With B on the second input, only A's polygons are in the output, so only they are grouped."), true);
    _axbPolygonsName = addString(tr("AxB Polygons Name"), kGeoBooleanParamAxBPolygonsName, tr("The name of the AxB Polygons group."), "axbpolys");
    _axaList = addBool(tr("AxA List"), kGeoBooleanParamAxAList, tr("Stores, per polygon of A, the polygons of A it crosses."), false);
    _axaListName = addString(tr("AxA List Name"), kGeoBooleanParamAxAListName, tr("The name of the AxA List attribute."), "axalist");
    _axbList = addBool(tr("AxB List"), kGeoBooleanParamAxBList, tr("Stores, per polygon, the polygons of the other set it crosses. With B on the second input, only A's polygons are in the output and hold a list."), false);
    _axbListName = addString(tr("AxB List Name"), kGeoBooleanParamAxBListName, tr("The name of the AxB List attribute."), "axblist");

    const KnobGroupPtr polygonCleanupGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Polygon Cleanup"), "polygonCleanup", false);
    parent = polygonCleanupGroup;
    _detriangulate = addChoice(tr("Detriangulate"), kGeoBooleanParamDetriangulate,
                               tr("The arrangement works on triangles; how many of them to join back into polygons."),
                               { option("all", tr("All Polygons"), tr("Joins the flat triangles of each source polygon back into polygons.")),
                                 option("onlyUnchanged", tr("Only Unchanged Polygons"), tr("Polygons nothing cut come out as they went in; cut ones stay triangles.")),
                                 option("none", tr("No Polygons"), tr("Every polygon comes out as triangles.")) });

    _assumeSeamPolygonsAreFlat = addBool(tr("Assume Seam Polygons Are Flat"), kGeoBooleanParamAssumeSeamPolygonsAreFlat,
                                         tr("Takes polygons along the seams to be flat, so they are cut in their own plane."), true);
    _uniquePointsAlongSeams = addBool(tr("Unique Points Along Seams"), kGeoBooleanParamUniquePointsAlongSeams,
                                      tr("Gives each side of a seam its own points, so the pieces are not connected."), false);
    _collapseTinySeamAdjacentEdges = addBool(tr("Collapse Tiny Seam-Adjacent Edges"), kGeoBooleanParamCollapseTinySeamAdjacentEdges,
                                             tr("Collapses edges next to the seams shorter than Edge Length Threshold."), true);
    {
        KnobDoublePtr k = createKnob<KnobDouble>(tr("Edge Length Threshold").toStdString());
        k->setName(kGeoBooleanParamEdgeLengthThreshold);
        k->setHintToolTip(tr("Edges next to a seam shorter than this collapse.").toStdString());
        k->setDefaultValue(1e-5);
        k->setMinimum(0.);
        k->setAnimationEnabled(false);
        polygonCleanupGroup->addKnob(k);
        _edgeLengthThreshold = k;
    }

    page = createKnob<KnobPage>(tr("Output Groups").toStdString());
    parent = page;
    _aInsideB = addBool(tr("A Inside B"), kGeoBooleanParamAInsideB, tr("Groups the output polygons from A that lie inside B."), false);
    _aInsideBName = addString(tr("A Inside B Name"), kGeoBooleanParamAInsideBName, tr("The name of the A Inside B group."), "ainsideb");
    _aOutsideB = addBool(tr("A Outside B"), kGeoBooleanParamAOutsideB, tr("Groups the output polygons from A that lie outside B."), false);
    _aOutsideBName = addString(tr("A Outside B Name"), kGeoBooleanParamAOutsideBName, tr("The name of the A Outside B group."), "aoutsideb");
    _bInsideA = addBool(tr("B Inside A"), kGeoBooleanParamBInsideA, tr("Groups the output polygons from B that lie inside A."), false);
    _bInsideAName = addString(tr("B Inside A Name"), kGeoBooleanParamBInsideAName, tr("The name of the B Inside A group."), "binsidea");
    _bOutsideA = addBool(tr("B Outside A"), kGeoBooleanParamBOutsideA, tr("Groups the output polygons from B that lie outside A."), false);
    _bOutsideAName = addString(tr("B Outside A Name"), kGeoBooleanParamBOutsideAName, tr("The name of the B Outside A group."), "boutsidea");

    GeoAttribOps::geoOpsAddSeparator(this, page, "seamGroupsSeparator");
    _aaSeams = addBool(tr("A-A Seams"), kGeoBooleanParamAASeams, tr("Groups the edges where A crosses itself."), false);
    _aaSeamsName = addString(tr("A-A Seams Name"), kGeoBooleanParamAASeamsName, tr("The name of the A-A Seams edge group."), "aaseams");
    _bbSeams = addBool(tr("B-B Seams"), kGeoBooleanParamBBSeams, tr("Groups the edges where B crosses itself."), false);
    _bbSeamsName = addString(tr("B-B Seams Name"), kGeoBooleanParamBBSeamsName, tr("The name of the B-B Seams edge group."), "bbseams");
    _abSeams = addBool(tr("A-B Seams"), kGeoBooleanParamABSeams, tr("Groups the edges where A and B cross."), false);
    _abSeamsName = addString(tr("A-B Seams Name"), kGeoBooleanParamABSeamsName, tr("The name of the A-B Seams edge group."), "abseams");

    updateVisibility();
}

void
GeoBoolean::updateVisibility()
{
    const auto enable = [](const KnobIPtr& knob, bool enabled) {
        if (knob) {
            knob->setAllDimensionsEnabled(enabled);
        }
    };
    const auto isOn = [](const KnobBoolWPtr& knob) {
        const KnobBoolPtr locked = knob.lock();

        return locked && locked->getValue();
    };
    const KnobChoicePtr operationKnob = _operation.lock();
    const int op = operationKnob ? operationKnob->getValue() : 0;

    enable(_subtract.lock(), op == (int)eGeoBooleanOperationSubtract);
    enable(_shatter.lock(), op == (int)eGeoBooleanOperationShatter);
    const bool builds = op != (int)eGeoBooleanOperationSeam && op != (int)eGeoBooleanOperationDetect;
    enable(_detriangulate.lock(), builds);
    const bool cleans = builds && op != (int)eGeoBooleanOperationResolve;
    for (const KnobIPtr& k : { KnobIPtr(_assumeSeamPolygonsAreFlat.lock()), KnobIPtr(_uniquePointsAlongSeams.lock()),
                               KnobIPtr(_collapseTinySeamAdjacentEdges.lock()) }) {
        enable(k, cleans);
    }
    enable(_edgeLengthThreshold.lock(), cleans && isOn(_collapseTinySeamAdjacentEdges));

    const auto show = [](const KnobGroupWPtr& group, bool visible) {
        if (const KnobGroupPtr locked = group.lock()) {
            locked->setSecret(!visible);
        }
    };
    show(_depthMatchingGroup, op == (int)eGeoBooleanOperationCustom);
    show(_seamCurvesGroup, op == (int)eGeoBooleanOperationSeam);
    show(_detectGroupsGroup, op == (int)eGeoBooleanOperationDetect);

    const std::pair<KnobBoolWPtr, KnobStringWPtr> detectKnobs[] = {
        { _axaPolygons, _axaPolygonsName },
        { _axbPolygons, _axbPolygonsName },
        { _axaList, _axaListName },
        { _axbList, _axbListName },
    };
    for (const auto& [toggle, name] : detectKnobs) {
        enable(name.lock(), isOn(toggle));
    }

    const std::pair<KnobBoolWPtr, KnobStringWPtr> sideGroups[] = {
        { _aInsideB, _aInsideBName },
        { _aOutsideB, _aOutsideBName },
        { _bInsideA, _bInsideAName },
        { _bOutsideA, _bOutsideAName },
    };
    for (const auto& [toggle, name] : sideGroups) {
        enable(toggle.lock(), builds);
        enable(name.lock(), builds && isOn(toggle));
    }
    const std::pair<KnobBoolWPtr, KnobStringWPtr> seamGroups[] = {
        { _aaSeams, _aaSeamsName },
        { _bbSeams, _bbSeamsName },
        { _abSeams, _abSeamsName },
    };
    for (const auto& [toggle, name] : seamGroups) {
        enable(toggle.lock(), builds);
        enable(name.lock(), builds && isOn(toggle));
    }
}

void
GeoBoolean::onKnobsLoaded()
{
    updateVisibility();
}

bool
GeoBoolean::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    const KnobI* watched[] = {
        _operation.lock().get(),
        _collapseTinySeamAdjacentEdges.lock().get(),
        _axaPolygons.lock().get(),
        _axbPolygons.lock().get(),
        _axaList.lock().get(),
        _axbList.lock().get(),
        _aInsideB.lock().get(),
        _aOutsideB.lock().get(),
        _bInsideA.lock().get(),
        _bOutsideA.lock().get(),
        _aaSeams.lock().get(),
        _bbSeams.lock().get(),
        _abSeams.lock().get(),
    };
    for (const KnobI* w : watched) {
        if (w && k == w) {
            updateVisibility();

            return true;
        }
    }

    return false;
}

GeoBooleanParams
GeoBoolean::readParams(double time,
                       ViewSpec view) const
{
    GeoBooleanParams p;
    p.aGroup = valueAt<std::string>(_aGroup, p.aGroup, time, view);
    p.aTreatAs = choiceAt(_aTreatAs, p.aTreatAs, eGeoBooleanTreatAsSurface, time, view);
    p.aResolveSelfIntersections = valueAt<bool>(_aResolveSelfIntersections, p.aResolveSelfIntersections, time, view);
    p.bGroup = valueAt<std::string>(_bGroup, p.bGroup, time, view);
    p.bTreatAs = choiceAt(_bTreatAs, p.bTreatAs, eGeoBooleanTreatAsSurface, time, view);
    p.bResolveSelfIntersections = valueAt<bool>(_bResolveSelfIntersections, p.bResolveSelfIntersections, time, view);

    p.operation = choiceAt(_operation, p.operation, eGeoBooleanOperationResolve, time, view);
    p.subtract = choiceAt(_subtract, p.subtract, eGeoBooleanSubtractBoth, time, view);
    p.shatter = choiceAt(_shatter, p.shatter, eGeoBooleanShatterBoth, time, view);
    p.detriangulate = choiceAt(_detriangulate, p.detriangulate, eGeoBooleanDetriangulateNone, time, view);

    p.assumeSeamPolygonsAreFlat = valueAt<bool>(_assumeSeamPolygonsAreFlat, p.assumeSeamPolygonsAreFlat, time, view);
    p.uniquePointsAlongSeams = valueAt<bool>(_uniquePointsAlongSeams, p.uniquePointsAlongSeams, time, view);
    p.collapseTinySeamAdjacentEdges = valueAt<bool>(_collapseTinySeamAdjacentEdges, p.collapseTinySeamAdjacentEdges, time, view);
    p.edgeLengthThreshold = valueAt<double>(_edgeLengthThreshold, p.edgeLengthThreshold, time, view);

    p.aDepthMin = valueAt<int>(_aDepthMin, p.aDepthMin, time, view);
    p.aDepthMax = valueAt<int>(_aDepthMax, p.aDepthMax, time, view);
    p.bDepthMin = valueAt<int>(_bDepthMin, p.bDepthMin, time, view);
    p.bDepthMax = valueAt<int>(_bDepthMax, p.bDepthMax, time, view);
    p.outputPiecesMatching = choiceAt(_outputPiecesMatching, p.outputPiecesMatching, eGeoBooleanPiecesMatchingExactlyOne, time, view);
    p.mergeAdjacentPieces = valueAt<bool>(_mergeAdjacentPieces, p.mergeAdjacentPieces, time, view);

    p.generateAASeams = valueAt<bool>(_generateAASeams, p.generateAASeams, time, view);
    p.generateBBSeams = valueAt<bool>(_generateBBSeams, p.generateBBSeams, time, view);
    p.generateABSeams = valueAt<bool>(_generateABSeams, p.generateABSeams, time, view);

    p.axaPolygons = valueAt<bool>(_axaPolygons, p.axaPolygons, time, view);
    p.axaPolygonsName = valueAt<std::string>(_axaPolygonsName, p.axaPolygonsName, time, view);
    p.axbPolygons = valueAt<bool>(_axbPolygons, p.axbPolygons, time, view);
    p.axbPolygonsName = valueAt<std::string>(_axbPolygonsName, p.axbPolygonsName, time, view);
    p.axaList = valueAt<bool>(_axaList, p.axaList, time, view);
    p.axaListName = valueAt<std::string>(_axaListName, p.axaListName, time, view);
    p.axbList = valueAt<bool>(_axbList, p.axbList, time, view);
    p.axbListName = valueAt<std::string>(_axbListName, p.axbListName, time, view);

    p.aInsideB = valueAt<bool>(_aInsideB, p.aInsideB, time, view);
    p.aInsideBName = valueAt<std::string>(_aInsideBName, p.aInsideBName, time, view);
    p.aOutsideB = valueAt<bool>(_aOutsideB, p.aOutsideB, time, view);
    p.aOutsideBName = valueAt<std::string>(_aOutsideBName, p.aOutsideBName, time, view);
    p.bInsideA = valueAt<bool>(_bInsideA, p.bInsideA, time, view);
    p.bInsideAName = valueAt<std::string>(_bInsideAName, p.bInsideAName, time, view);
    p.bOutsideA = valueAt<bool>(_bOutsideA, p.bOutsideA, time, view);
    p.bOutsideAName = valueAt<std::string>(_bOutsideAName, p.bOutsideAName, time, view);
    p.aaSeams = valueAt<bool>(_aaSeams, p.aaSeams, time, view);
    p.aaSeamsName = valueAt<std::string>(_aaSeamsName, p.aaSeamsName, time, view);
    p.bbSeams = valueAt<bool>(_bbSeams, p.bbSeams, time, view);
    p.bbSeamsName = valueAt<std::string>(_bbSeamsName, p.bbSeamsName, time, view);
    p.abSeams = valueAt<bool>(_abSeams, p.abSeams, time, view);
    p.abSeamsName = valueAt<std::string>(_abSeamsName, p.abSeamsName, time, view);

    return p;
}

StatusEnum
GeoBoolean::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    const GeoBooleanParams p = readParams(args.time, args.view);
    std::vector<std::string> warnings;
    std::vector<std::string> notes;
    GeoDetail result;
    try {
        if (!apply(args.getInputDetail(0), args.getInputDetail(1), p, &result, errorMessage, &warnings, &notes)) {
            clearPersistentMessage(false);

            return eStatusFailed;
        }
    } catch (const std::exception& e) {
        if (errorMessage) {
            *errorMessage = e.what();
        }
        clearPersistentMessage(false);

        return eStatusFailed;
    }
    *outputDetail = std::make_shared<const GeoDetail>(std::move(result));

    const auto join = [](const std::vector<std::string>& lines) {
        std::string text;
        for (const std::string& line : lines) {
            text += (text.empty() ? "" : "\n") + line;
        }

        return text;
    };
    if (!warnings.empty()) {
        std::vector<std::string> all = warnings;
        all.insert(all.end(), notes.begin(), notes.end());
        setPersistentMessage(eMessageTypeWarning, join(all));
    } else if (!notes.empty()) {
        setPersistentMessage(eMessageTypeInfo, join(notes));
    } else {
        clearPersistentMessage(false);
    }

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
