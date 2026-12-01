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

#ifndef Engine_Geo_GeoDictJson_h
#define Engine_Geo_GeoDictJson_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>

#include "Engine/Geo/GeoDict.h"

NATRON_NAMESPACE_ENTER

/** @brief A JSON parse error; offset() is the byte offset into the text where it was found. */
class GeoDictJsonError : public std::runtime_error {
public:
    GeoDictJsonError(const std::string& message, std::size_t offset);

    /** @brief A byte offset into the parsed text. */
    std::size_t offset() const noexcept
    {
        return _offset;
    }

    /** @brief What is wrong, without the offset or the prefix what() adds. */
    const std::string& message() const noexcept
    {
        return _message;
    }

private:
    std::string _message;
    std::size_t _offset;
};

/**
 * @brief Parses RFC 8259 JSON whose top level is an object. A number with a fraction or an
 * exponent is a float, any other number an int (out-of-range ints are errors). true and false
 * become the ints 1 and 0; null, nested arrays and arrays mixing strings, numbers and objects
 * are errors. An array of ints and floats is a float array; an empty array is an empty int
 * array. Repeated keys are errors. Throws GeoDictJsonError.
 **/
GeoDictConstPtr geoDictFromJson(std::string_view json);

/**
 * @brief Compact JSON with keys in sorted order, so equal dicts give equal text. Floats always
 * carry a fraction or an exponent so they read back as floats. Throws std::invalid_argument on
 * an infinite or NaN float, which JSON cannot represent.
 **/
std::string geoDictToJson(const GeoDict& dict);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoDictJson_h
