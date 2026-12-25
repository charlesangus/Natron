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

#include "GeoGroupSelection.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <set>

#include "Engine/Geo/GeoGroupOps.h"

NATRON_NAMESPACE_ENTER

namespace {

GeoAttribClassEnum
attribClassOf(GeoSelectionClassEnum cls)
{
    switch (cls) {
    case eGeoSelectionClassVertices:
        return eGeoAttribClassVertex;
    case eGeoSelectionClassPrimitives:
        return eGeoAttribClassPrimitive;
    case eGeoSelectionClassPoints:
    case eGeoSelectionClassEdges:
        break;
    }

    return eGeoAttribClassPoint;
}

GeoElementMask
liveMask(const GeoDetail& detail,
         GeoSelectionClassEnum cls)
{
    const GeoIndexMap& map = detail.indexMap(attribClassOf(cls));
    GeoElementMask mask(std::size_t(map.offsetSize()), 0);
    map.forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        mask[std::size_t(offset)] = 1;
    });

    return mask;
}

bool
has(const GeoElementMask& mask,
    GeoOffset offset)
{
    return offset >= 0 && std::size_t(offset) < mask.size() && mask[std::size_t(offset)];
}

bool
hasEdge(std::span<const GeoEdge> sorted,
        const GeoEdge& edge)
{
    return std::binary_search(sorted.begin(), sorted.end(), edge);
}

std::vector<GeoEdge>
sortedEdges(std::span<const GeoEdge> edges)
{
    std::vector<GeoEdge> out(edges.begin(), edges.end());
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());

    return out;
}

GeoElementMask
pointsToVertices(const GeoDetail& detail,
                 const GeoElementMask& points)
{
    GeoElementMask out(std::size_t(detail.vertexMap().offsetSize()), 0);
    detail.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
        if (has(points, detail.vertexPoint(v)) && detail.pointMap().isLive(detail.vertexPoint(v))) {
            out[std::size_t(v)] = 1;
        }
    });

    return out;
}

GeoElementMask
verticesToPoints(const GeoDetail& detail,
                 const GeoElementMask& vertices)
{
    GeoElementMask out(std::size_t(detail.pointMap().offsetSize()), 0);
    detail.vertexMap().forEachLive([&](GeoIndex /*index*/, GeoOffset v) {
        const GeoOffset p = detail.vertexPoint(v);
        if (has(vertices, v) && detail.pointMap().isLive(p)) {
            out[std::size_t(p)] = 1;
        }
    });

    return out;
}

GeoElementMask
verticesToPrimitives(const GeoDetail& detail,
                     const GeoElementMask& vertices)
{
    GeoElementMask out(std::size_t(detail.primitiveMap().offsetSize()), 0);
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoVertexRange range = detail.primitiveVertices(prim);
        if (range.count <= 0) {
            return;
        }
        for (GeoOffset i = 0; i < range.count; ++i) {
            if (!has(vertices, range.start + i)) {
                return;
            }
        }
        out[std::size_t(prim)] = 1;
    });

    return out;
}

GeoElementMask
primitivesToVertices(const GeoDetail& detail,
                     const GeoElementMask& primitives)
{
    GeoElementMask out(std::size_t(detail.vertexMap().offsetSize()), 0);
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!has(primitives, prim)) {
            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(prim);
        for (GeoOffset i = 0; i < range.count; ++i) {
            if (detail.vertexMap().isLive(range.start + i)) {
                out[std::size_t(range.start + i)] = 1;
            }
        }
    });

    return out;
}

GeoElementMask
edgesToPrimitives(const GeoDetail& detail,
                  std::span<const GeoEdge> edges)
{
    const std::vector<GeoEdge> sorted = sortedEdges(edges);
    GeoElementMask out(std::size_t(detail.primitiveMap().offsetSize()), 0);
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        bool any = false;
        bool all = true;
        geoForEachPrimitiveEdge(detail, prim, [&](const GeoEdge& edge) {
            any = true;
            all = all && hasEdge(sorted, edge);
        });
        out[std::size_t(prim)] = (any && all) ? 1 : 0;
    });

    return out;
}

bool
anyGroupMatches(const std::vector<std::string>& names,
                std::string_view term)
{
    return std::any_of(names.begin(), names.end(), [&](const std::string& n) {
        return geoGlobMatch(term, n);
    });
}

bool
namesGroupOf(const GeoDetail& detail,
             std::string_view term,
             GeoSelectionClassEnum cls)
{
    if (cls == eGeoSelectionClassEdges) {
        return anyGroupMatches(detail.edgeGroupNames(), term);
    }

    return anyGroupMatches(detail.groupNames(attribClassOf(cls)), term);
}

// Edges compare point attributes at both ends and vertices fall back to point attributes, so
// those classes read a point attribute without converting.
bool
readsAttribute(const GeoDetail& detail,
               const std::string& name,
               GeoSelectionClassEnum cls)
{
    switch (cls) {
    case eGeoSelectionClassEdges:
        return detail.findAttribute(eGeoAttribClassPoint, name) != nullptr;
    case eGeoSelectionClassVertices:
        return detail.findAttribute(eGeoAttribClassVertex, name) || detail.findAttribute(eGeoAttribClassPoint, name);
    case eGeoSelectionClassPoints:
    case eGeoSelectionClassPrimitives:
        break;
    }

    return detail.findAttribute(attribClassOf(cls), name) != nullptr;
}

/**
 * The class @p term names: @p preferred when it names that class, otherwise the first class it
 * names, primitives before points before vertices before edges. Numbers, "*" and names no class
 * has name nothing.
 **/
std::optional<GeoSelectionClassEnum>
namedClass(const GeoDetail& detail,
           std::string_view term,
           std::optional<GeoSelectionClassEnum> preferred)
{
    if (term.empty() || term == "*" || std::isdigit((unsigned char)term.front())) {
        return std::nullopt;
    }
    if (term.front() == '@') {
        GeoAttribCompare compare;
        std::string ignored;
        if (!geoParseAttribCompare(term, &compare, &ignored)) {
            return std::nullopt;
        }
        if (preferred && readsAttribute(detail, compare.attribute, *preferred)) {
            return preferred;
        }
        for (GeoAttribClassEnum cls : { eGeoAttribClassPrimitive, eGeoAttribClassPoint, eGeoAttribClassVertex }) {
            if (detail.findAttribute(cls, compare.attribute)) {
                return cls == eGeoAttribClassPrimitive ? eGeoSelectionClassPrimitives
                                                       : (cls == eGeoAttribClassPoint ? eGeoSelectionClassPoints : eGeoSelectionClassVertices);
            }
        }
        const std::string_view group = geoGroupAttributeName(compare.attribute);
        if (!group.empty()) {
            if (preferred && *preferred != eGeoSelectionClassEdges && detail.findGroup(attribClassOf(*preferred), group)) {
                return preferred;
            }
            for (GeoSelectionClassEnum cls : { eGeoSelectionClassPrimitives, eGeoSelectionClassPoints, eGeoSelectionClassVertices }) {
                if (detail.findGroup(attribClassOf(cls), group)) {
                    return cls;
                }
            }
        }

        return std::nullopt;
    }
    if (term.size() > 1 && term.front() == 'p' && std::isdigit((unsigned char)term[1])) {
        return eGeoSelectionClassEdges;
    }
    if (preferred && namesGroupOf(detail, term, *preferred)) {
        return preferred;
    }
    for (GeoSelectionClassEnum cls : { eGeoSelectionClassPrimitives, eGeoSelectionClassPoints, eGeoSelectionClassVertices, eGeoSelectionClassEdges }) {
        if (namesGroupOf(detail, term, cls)) {
            return cls;
        }
    }

    return std::nullopt;
}

std::string_view
bareTerm(std::string_view token,
         bool* remove,
         bool* negate)
{
    *remove = !token.empty() && token.front() == '^';
    if (*remove) {
        token.remove_prefix(1);
    }
    *negate = !token.empty() && token.front() == '!';
    if (*negate) {
        token.remove_prefix(1);
    }

    return token;
}

struct TermSelection {
    GeoSelectionClassEnum cls = eGeoSelectionClassPoints;
    GeoElementMask mask;
    std::vector<GeoEdge> edges;
};

bool
evaluateTerm(const GeoDetail& detail,
             std::string_view term,
             GeoSelectionClassEnum cls,
             TermSelection* out,
             std::string* error)
{
    out->cls = cls;
    if (cls == eGeoSelectionClassEdges) {
        std::set<GeoEdge> edges;
        if (!geoSelectEdges(detail, std::string(term), &edges, error)) {
            return false;
        }
        out->edges.assign(edges.begin(), edges.end());

        return true;
    }

    return geoSelectElements(detail, attribClassOf(cls), term, &out->mask, error);
}

} // anonymous namespace

const char*
geoSelectionClassId(GeoSelectionClassEnum cls)
{
    switch (cls) {
    case eGeoSelectionClassPoints:
        return "points";
    case eGeoSelectionClassVertices:
        return "vertices";
    case eGeoSelectionClassPrimitives:
        return "primitives";
    case eGeoSelectionClassEdges:
        return "edges";
    }

    return "points";
}

bool
geoSelectionClassFromId(std::string_view id,
                        GeoSelectionClassEnum* cls)
{
    for (GeoSelectionClassEnum c : { eGeoSelectionClassPoints, eGeoSelectionClassVertices, eGeoSelectionClassPrimitives, eGeoSelectionClassEdges }) {
        if (id == geoSelectionClassId(c)) {
            *cls = c;

            return true;
        }
    }

    return false;
}

GeoElementMask
geoConvertSelection(const GeoDetail& detail,
                    GeoSelectionClassEnum from,
                    const GeoElementMask& mask,
                    std::span<const GeoEdge> edges,
                    GeoSelectionClassEnum to)
{
    if (to == eGeoSelectionClassEdges) {
        return GeoElementMask();
    }
    if (from == to) {
        GeoElementMask out = liveMask(detail, to);
        for (std::size_t i = 0; i < out.size(); ++i) {
            out[i] = (out[i] && i < mask.size() && mask[i]) ? 1 : 0;
        }

        return out;
    }
    switch (from) {
    case eGeoSelectionClassPoints:
        if (to == eGeoSelectionClassVertices) {
            return pointsToVertices(detail, mask);
        }

        return geoPromotePointsToPrimitives(detail, mask, true);
    case eGeoSelectionClassVertices:
        if (to == eGeoSelectionClassPoints) {
            return verticesToPoints(detail, mask);
        }

        return verticesToPrimitives(detail, mask);
    case eGeoSelectionClassPrimitives:
        if (to == eGeoSelectionClassPoints) {
            return geoPromotePrimitivesToPoints(detail, mask);
        }

        return primitivesToVertices(detail, mask);
    case eGeoSelectionClassEdges:
        if (to == eGeoSelectionClassPrimitives) {
            return edgesToPrimitives(detail, edges);
        }
        if (to == eGeoSelectionClassVertices) {
            return pointsToVertices(detail, geoPromoteEdgesToPoints(detail, edges));
        }

        return geoPromoteEdgesToPoints(detail, edges);
    }

    return GeoElementMask();
}

std::vector<GeoEdge>
geoConvertSelectionToEdges(const GeoDetail& detail,
                           GeoSelectionClassEnum from,
                           const GeoElementMask& mask,
                           std::span<const GeoEdge> edges)
{
    switch (from) {
    case eGeoSelectionClassPoints:
        return geoPromotePointsToEdges(detail, mask, true);
    case eGeoSelectionClassVertices:
        return geoPromotePointsToEdges(detail, verticesToPoints(detail, mask), true);
    case eGeoSelectionClassPrimitives:
        return geoPromotePrimitivesToEdges(detail, mask);
    case eGeoSelectionClassEdges:
        break;
    }
    const std::set<GeoEdge> all = geoAllEdges(detail);
    std::vector<GeoEdge> out;
    for (const GeoEdge& e : sortedEdges(edges)) {
        if (all.count(e)) {
            out.push_back(e);
        }
    }

    return out;
}

GeoElementMask
GeoGroupSelection::elements(const GeoDetail& detail,
                            GeoAttribClassEnum cls) const
{
    switch (cls) {
    case eGeoAttribClassPoint:
        return points(detail);
    case eGeoAttribClassVertex:
        return vertices(detail);
    case eGeoAttribClassPrimitive:
        return primitives(detail);
    case eGeoAttribClassDetail:
        break;
    }

    return GeoElementMask(1, 1);
}

GeoElementMask
GeoGroupSelection::points(const GeoDetail& detail) const
{
    if (_everything) {
        return liveMask(detail, eGeoSelectionClassPoints);
    }

    return geoConvertSelection(detail, _class, _mask, _edges, eGeoSelectionClassPoints);
}

GeoElementMask
GeoGroupSelection::vertices(const GeoDetail& detail) const
{
    if (_everything) {
        return liveMask(detail, eGeoSelectionClassVertices);
    }

    return geoConvertSelection(detail, _class, _mask, _edges, eGeoSelectionClassVertices);
}

GeoElementMask
GeoGroupSelection::primitives(const GeoDetail& detail) const
{
    if (_everything) {
        return liveMask(detail, eGeoSelectionClassPrimitives);
    }

    return geoConvertSelection(detail, _class, _mask, _edges, eGeoSelectionClassPrimitives);
}

std::vector<GeoEdge>
GeoGroupSelection::edges(const GeoDetail& detail) const
{
    if (_everything) {
        const std::set<GeoEdge> all = geoAllEdges(detail);

        return std::vector<GeoEdge>(all.begin(), all.end());
    }

    return geoConvertSelectionToEdges(detail, _class, _mask, _edges);
}

bool
geoResolveGroupSelection(const GeoDetail& detail,
                         std::string_view pattern,
                         std::optional<GeoSelectionClassEnum> type,
                         const GeoGroupSelectionRules& rules,
                         GeoGroupSelection* selection,
                         std::string* error)
{
    *selection = GeoGroupSelection();
    const std::vector<std::string_view> tokens = geoSplitPattern(pattern);
    if (tokens.empty()) {
        return true;
    }
    const auto allowed = [&](GeoSelectionClassEnum c) {
        return rules.classes.empty() || std::find(rules.classes.begin(), rules.classes.end(), c) != rules.classes.end();
    };
    const GeoSelectionClassEnum fallback = allowed(rules.fallback) ? rules.fallback : rules.classes.front();

    GeoSelectionClassEnum cls = fallback;
    if (type) {
        cls = allowed(*type) ? *type : fallback;
    } else if (rules.classes.size() == 1) {
        cls = rules.classes.front();
    } else {
        std::optional<GeoSelectionClassEnum> found;
        std::string_view firstToken;
        for (std::string_view token : tokens) {
            bool remove = false;
            bool negate = false;
            const std::optional<GeoSelectionClassEnum> named = namedClass(detail, bareTerm(token, &remove, &negate), std::nullopt);
            if (!named) {
                continue;
            }
            if (!found) {
                found = named;
                firstToken = token;
            } else if (*named != *found) {
                if (error) {
                    *error = "the group mixes " + std::string(geoSelectionClassId(*found)) + " (\"" + std::string(firstToken) + "\") and "
                        + geoSelectionClassId(*named) + " (\"" + std::string(token) + "\"); set the group type instead of guessing";
                }

                return false;
            }
        }
        if (found && allowed(*found)) {
            cls = *found;
        }
    }

    const bool edges = cls == eGeoSelectionClassEdges;
    GeoElementMask live;
    std::vector<GeoEdge> allEdges;
    if (edges) {
        const std::set<GeoEdge> all = geoAllEdges(detail);
        allEdges.assign(all.begin(), all.end());
    } else {
        live = liveMask(detail, cls);
    }
    GeoElementMask mask(live.size(), 0);
    std::set<GeoEdge> edgeSet;
    for (std::string_view token : tokens) {
        bool remove = false;
        bool negate = false;
        const std::string_view term = bareTerm(token, &remove, &negate);
        TermSelection hit;
        hit.cls = cls;
        hit.mask.assign(live.size(), 0);
        if (!term.empty()) {
            TermSelection evaluated;
            const GeoSelectionClassEnum termClass = namedClass(detail, term, cls).value_or(cls);
            if (!evaluateTerm(detail, term, termClass, &evaluated, error)) {
                return false;
            }
            if (edges) {
                hit.edges = geoConvertSelectionToEdges(detail, termClass, evaluated.mask, evaluated.edges);
            } else {
                hit.mask = geoConvertSelection(detail, termClass, evaluated.mask, evaluated.edges, cls);
            }
        }
        if (edges) {
            std::vector<GeoEdge> picked;
            if (negate) {
                std::set_difference(allEdges.begin(), allEdges.end(), hit.edges.begin(), hit.edges.end(), std::back_inserter(picked));
            } else {
                picked = std::move(hit.edges);
            }
            for (const GeoEdge& e : picked) {
                if (remove) {
                    edgeSet.erase(e);
                } else {
                    edgeSet.insert(e);
                }
            }
        } else {
            for (std::size_t i = 0; i < mask.size(); ++i) {
                const bool picked = negate ? (live[i] && !has(hit.mask, GeoOffset(i))) : has(hit.mask, GeoOffset(i));
                if (picked) {
                    mask[i] = remove ? 0 : 1;
                }
            }
        }
    }

    selection->_everything = false;
    selection->_class = cls;
    selection->_mask = std::move(mask);
    selection->_edges.assign(edgeSet.begin(), edgeSet.end());

    return true;
}

bool
geoSelectGroupAs(const GeoDetail& detail,
                 std::string_view pattern,
                 GeoSelectionClassEnum cls,
                 GeoElementMask* mask,
                 std::string* error)
{
    const GeoGroupSelectionRules rules { { cls }, cls };
    GeoGroupSelection selection;
    if (!geoResolveGroupSelection(detail, pattern, cls, rules, &selection, error)) {
        return false;
    }
    *mask = selection.elements(detail, attribClassOf(cls));

    return true;
}

GeoSelectionClassEnum
geoSelectionClassOf(GeoAttribClassEnum cls)
{
    switch (cls) {
    case eGeoAttribClassVertex:
        return eGeoSelectionClassVertices;
    case eGeoAttribClassPrimitive:
        return eGeoSelectionClassPrimitives;
    case eGeoAttribClassPoint:
    case eGeoAttribClassDetail:
        break;
    }

    return eGeoSelectionClassPoints;
}

NATRON_NAMESPACE_EXIT
