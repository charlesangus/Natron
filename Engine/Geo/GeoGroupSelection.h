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

#ifndef Engine_Geo_GeoGroupSelection_h
#define Engine_Geo_GeoGroupSelection_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/**
 * The element class a group pattern is read in. Its option id ("points", "vertices",
 * "primitives", "edges") is the Group Type menu entry naming it; "guess" names none.
 **/
enum GeoSelectionClassEnum {
    eGeoSelectionClassPoints = 0,
    eGeoSelectionClassVertices,
    eGeoSelectionClassPrimitives,
    eGeoSelectionClassEdges,
};

/** @brief The Group Type option id of @p cls. */
const char* geoSelectionClassId(GeoSelectionClassEnum cls);

/** @brief The class an option id names; false for "guess" and unknown ids. */
bool geoSelectionClassFromId(std::string_view id, GeoSelectionClassEnum* cls);

/** @brief What a node's group knobs take. */
struct GeoGroupSelectionRules {
    // The classes the node reads its group in, in Group Type menu order. A node with one class
    // has no Group Type menu and converts every group into that class.
    std::vector<GeoSelectionClassEnum> classes;
    // What guessing resolves to when the pattern names no class; must be one of classes.
    GeoSelectionClassEnum fallback = eGeoSelectionClassPrimitives;
};

/**
 * @brief The elements a group pattern selects, read in one class and handed out in any.
 *
 * Resolution (geoResolveGroupSelection()):
 *   - a blank pattern selects every element of every class;
 *   - the pattern is read in the Group Type's class, or under Guess in the class its terms name
 *     (a primitive group before a point group before a vertex group before an edge group, a
 *     point path "pA-B" naming edges, "@attr" naming its attribute's class) and otherwise in
 *     the rules' fallback; a guessed class the node does not take reads as the fallback;
 *   - each term naming another class than the one read in (a group or "@attr" only that class
 *     has, or a point path outside edges) is selected in its own class and converted, so a
 *     group of any class works with any Group Type; "!" and "^" then apply as in
 *     geoSelectElements().
 *
 * Conversion, the same for terms and for the classes a node asks for:
 *   - points: to vertices on them, to primitives all of whose points are in, to edges with both
 *     ends in;
 *   - vertices: to their points, to primitives all of whose vertices are in, to edges through
 *     their points;
 *   - primitives: to all their points, vertices and edges;
 *   - edges: to their endpoints, to the vertices on those, to primitives all of whose edges are
 *     in (packed primitives have no edges and are never selected by edges).
 *
 * Masks are indexed by storage offset of the detail the selection was resolved on, which must
 * be the detail passed to the accessors.
 **/
class GeoGroupSelection {
public:
    /** @brief Selects every element: what a blank pattern resolves to. */
    GeoGroupSelection() = default;

    /** @brief True for a blank pattern: every element of every class. */
    bool everything() const { return _everything; }

    /** @brief The class the pattern was read in; meaningless when everything() is true. */
    GeoSelectionClassEnum groupClass() const { return _class; }

    /** @brief The selection as a mask over @p cls; the detail class is always fully selected. */
    GeoElementMask elements(const GeoDetail& detail, GeoAttribClassEnum cls) const;

    GeoElementMask points(const GeoDetail& detail) const;
    GeoElementMask vertices(const GeoDetail& detail) const;
    GeoElementMask primitives(const GeoDetail& detail) const;

    /** @brief The selected edges, sorted and distinct. */
    std::vector<GeoEdge> edges(const GeoDetail& detail) const;

private:
    friend bool geoResolveGroupSelection(const GeoDetail&, std::string_view, std::optional<GeoSelectionClassEnum>,
                                         const GeoGroupSelectionRules&, GeoGroupSelection*, std::string*);

    bool _everything = true;
    GeoSelectionClassEnum _class = eGeoSelectionClassPoints;
    GeoElementMask _mask;
    std::vector<GeoEdge> _edges;
};

/**
 * @brief Reads @p pattern into @p selection. @p type is the Group Type's class, or nullopt for
 * Guess; a type outside the rules' classes reads in the fallback. Returns false with @p error
 * set for a malformed term, or under Guess when the node takes more than one class and the
 * terms name different classes.
 **/
bool geoResolveGroupSelection(const GeoDetail& detail,
                              std::string_view pattern,
                              std::optional<GeoSelectionClassEnum> type,
                              const GeoGroupSelectionRules& rules,
                              GeoGroupSelection* selection,
                              std::string* error);

/**
 * @brief Reads @p pattern in the one class @p cls, terms of other classes converted, as a mask
 * over that class: blank selects every live element. For groups with a fixed class and no Group
 * Type. Edges read as their endpoints.
 **/
bool geoSelectGroupAs(const GeoDetail& detail,
                      std::string_view pattern,
                      GeoSelectionClassEnum cls,
                      GeoElementMask* mask,
                      std::string* error);

/** @brief The selection class whose elements are @p cls; points for the detail class. */
GeoSelectionClassEnum geoSelectionClassOf(GeoAttribClassEnum cls);

/** @brief The elements of @p from converted to the mask class @p to, by the rules above. */
GeoElementMask geoConvertSelection(const GeoDetail& detail,
                                   GeoSelectionClassEnum from,
                                   const GeoElementMask& mask,
                                   std::span<const GeoEdge> edges,
                                   GeoSelectionClassEnum to);

/** @brief The elements of @p from converted to edges, by the rules above. */
std::vector<GeoEdge> geoConvertSelectionToEdges(const GeoDetail& detail,
                                                GeoSelectionClassEnum from,
                                                const GeoElementMask& mask,
                                                std::span<const GeoEdge> edges);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoGroupSelection_h
