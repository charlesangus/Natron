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

#include "GeoGroupSummary.h"

#include <algorithm>
#include <cctype>
#include <cstdint>

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoGroup.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kSummarisedAttributes[] = { "name", "path" };

bool
byName(const GeoGroupSummaryEntry& a,
       const GeoGroupSummaryEntry& b)
{
    return a.name < b.name;
}

std::vector<GeoGroupSummaryEntry>
elementGroups(const GeoDetail& detail,
              GeoAttribClassEnum cls)
{
    std::vector<GeoGroupSummaryEntry> out;
    const GeoIndexMap& map = detail.indexMap(cls);
    for (const std::string& name : detail.groupNames(cls)) {
        if (const GeoElementGroup* group = detail.findGroup(cls, name)) {
            out.push_back(GeoGroupSummaryEntry { name, group->countLive(map) });
        }
    }
    std::sort(out.begin(), out.end(), byName);

    return out;
}

bool
summariseValues(const GeoDetail& detail,
                GeoAttribClassEnum cls,
                const char* name,
                std::size_t maxValues,
                GeoAttributeValueSummary* out)
{
    const GeoAttribute* attribute = detail.findAttribute(cls, name);
    if (!attribute || (attribute->storage() != eGeoStorageString) || attribute->isArray() || (attribute->tupleSize() != 1)) {
        return false;
    }
    const GeoStringTable& table = attribute->stringTable();
    // Counting table indices keeps the pass over the elements free of string compares.
    std::vector<GeoIndex> counts(table.size(), 0);
    detail.indexMap(cls).forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        const std::int32_t s = attribute->get<std::int32_t>(std::size_t(offset));
        if ((s >= 0) && (std::size_t(s) < counts.size())) {
            ++counts[std::size_t(s)];
        }
    });
    out->cls = cls;
    out->attribute = name;
    for (std::size_t i = 0; i < counts.size(); ++i) {
        const std::string& value = table.at(std::int32_t(i));
        if ((counts[i] > 0) && !value.empty()) {
            out->values.push_back(GeoGroupSummaryEntry { value, counts[i] });
        }
    }
    std::sort(out->values.begin(), out->values.end(), byName);
    if (out->values.size() > maxValues) {
        out->values.resize(maxValues);
        out->truncated = true;
    }

    return true;
}

bool
needsQuotes(std::string_view value)
{
    if (value.empty()) {
        return true;
    }
    for (const char c : value) {
        if (std::isspace((unsigned char)c) || (c == '"') || (c == '\'')) {
            return true;
        }
    }

    return false;
}

} // namespace

const GeoAttributeValueSummary*
GeoGroupSummary::findValues(GeoAttribClassEnum cls,
                            std::string_view attribute) const
{
    for (const GeoAttributeValueSummary& v : values) {
        if ((v.cls == cls) && (v.attribute == attribute)) {
            return &v;
        }
    }

    return nullptr;
}

GeoGroupSummary
geoSummarizeGroups(const GeoDetail& detail,
                   bool withValues,
                   std::size_t maxValues)
{
    GeoGroupSummary summary;
    summary.points = elementGroups(detail, eGeoAttribClassPoint);
    summary.primitives = elementGroups(detail, eGeoAttribClassPrimitive);
    for (const std::string& name : detail.edgeGroupNames()) {
        if (const GeoEdgeGroup* group = detail.findEdgeGroup(name)) {
            summary.edges.push_back(GeoGroupSummaryEntry { name, GeoIndex(group->countLive(detail.pointMap())) });
        }
    }
    std::sort(summary.edges.begin(), summary.edges.end(), byName);
    if (withValues) {
        for (const GeoAttribClassEnum cls : { eGeoAttribClassPrimitive, eGeoAttribClassPoint }) {
            for (const char* name : kSummarisedAttributes) {
                GeoAttributeValueSummary values;
                if (summariseValues(detail, cls, name, maxValues, &values)) {
                    summary.values.push_back(std::move(values));
                }
            }
        }
    }

    return summary;
}

std::string
geoAttributeValueTerm(std::string_view attribute,
                      std::string_view value)
{
    // '=' on strings is a glob match, and the parser strips one pair of quotes with no escapes:
    // such a value cannot be written as a term selecting it alone.
    const bool hasDouble = value.find('"') != std::string_view::npos;
    const bool hasSingle = value.find('\'') != std::string_view::npos;
    if ((hasDouble && hasSingle) || (value.find_first_of("*?") != std::string_view::npos)) {
        return std::string();
    }
    std::string term = "@";
    term += attribute;
    term += '=';
    if (!needsQuotes(value)) {
        term += value;

        return term;
    }
    const char quote = hasDouble ? '\'' : '"';
    term += quote;
    term += value;
    term += quote;

    return term;
}

NATRON_NAMESPACE_EXIT
