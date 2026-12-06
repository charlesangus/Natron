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

#ifndef Engine_Geo_GeoGroupSummary_h
#define Engine_Geo_GeoGroupSummary_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

struct GeoGroupSummaryEntry {
    std::string name;
    GeoIndex count = 0;
};

/** @brief The distinct values of one single-component string attribute, with how many live elements hold each. */
struct GeoAttributeValueSummary {
    GeoAttribClassEnum cls = eGeoAttribClassPrimitive;
    std::string attribute;
    std::vector<GeoGroupSummaryEntry> values;
    // More distinct values than the summary keeps; values holds the first ones by name.
    bool truncated = false;
};

/**
 * @brief What a group pattern over a detail can name: its point, primitive and edge groups with
 * their live member counts, sorted by name, and the values of its name and path string
 * attributes. Edges have no attributes, so no values are summarised for them.
 **/
struct GeoGroupSummary {
    std::vector<GeoGroupSummaryEntry> points;
    std::vector<GeoGroupSummaryEntry> primitives;
    std::vector<GeoGroupSummaryEntry> edges;
    std::vector<GeoAttributeValueSummary> values;

    // The values summary of attribute on cls, or null when the detail has none.
    const GeoAttributeValueSummary* findValues(GeoAttribClassEnum cls, std::string_view attribute) const;
};

inline constexpr std::size_t kGeoGroupSummaryMaxValues = 4096;

/**
 * @brief Summarises detail. Without withValues the attribute values, which take a pass over
 * every element, are left out. At most maxValues values are kept per attribute.
 **/
GeoGroupSummary geoSummarizeGroups(const GeoDetail& detail,
                                   bool withValues,
                                   std::size_t maxValues = kGeoGroupSummaryMaxValues);

/**
 * @brief The pattern term selecting the elements whose attribute equals value, quoted when the
 * value needs it. Empty when no term selects exactly those: value holds '*' or '?', or both
 * quote kinds.
 **/
std::string geoAttributeValueTerm(std::string_view attribute,
                                  std::string_view value);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoGroupSummary_h
