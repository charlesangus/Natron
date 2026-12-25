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

#ifndef Engine_Nodes_Geometry_GeoEditText_h
#define Engine_Nodes_Geometry_GeoEditText_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <charconv>
#include <cstddef>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Reading and writing the one-line record text the geometry edit nodes store their edits
 * in: records split on a separator, words split on spaces, numbers in the shortest form that
 * reads back exactly.
 **/
namespace GeoEditText {
inline void
appendNumber(std::string* out,
             double value)
{
    char buffer[64];
    const std::to_chars_result r = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out->append(buffer, r.ptr);
}

inline void
appendNumber(std::string* out,
             GeoIndex value)
{
    char buffer[32];
    const std::to_chars_result r = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out->append(buffer, r.ptr);
}

// Every part, empty ones included, so that "a;;b" has three.
inline std::vector<std::string_view>
splitOn(std::string_view s,
        char separator)
{
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (start <= s.size()) {
        const std::size_t end = s.find(separator, start);
        const std::size_t stop = (end == std::string_view::npos) ? s.size() : end;
        parts.push_back(s.substr(start, stop - start));
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }

    return parts;
}

inline std::vector<std::string_view>
words(std::string_view record)
{
    std::vector<std::string_view> out;
    for (std::string_view w : splitOn(record, ' ')) {
        if (!w.empty()) {
            out.push_back(w);
        }
    }

    return out;
}

// False unless the whole of @p s is the number.
template <typename T>
bool
parseNumber(std::string_view s,
            T* value)
{
    const char* end = s.data() + s.size();
    const std::from_chars_result r = std::from_chars(s.data(), end, *value);

    return (r.ec == std::errc()) && (r.ptr == end);
}
} // namespace GeoEditText

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoEditText_h
