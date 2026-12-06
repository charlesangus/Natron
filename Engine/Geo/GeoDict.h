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

#ifndef Engine_Geo_GeoDict_h
#define Engine_Geo_GeoDict_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

class GeoDict;
typedef std::shared_ptr<const GeoDict> GeoDictConstPtr;

/** @brief Matches the alternative order of GeoDictValue::Storage. */
enum GeoDictValueTypeEnum {
    eGeoDictValueTypeInt = 0,
    eGeoDictValueTypeFloat,
    eGeoDictValueTypeString,
    eGeoDictValueTypeIntArray,
    eGeoDictValueTypeFloatArray,
    eGeoDictValueTypeStringArray,
    eGeoDictValueTypeDict,
    eGeoDictValueTypeDictArray,
};

/**
 * @brief One value of a GeoDict. Ints and floats are distinct types. Floats compare and hash by
 * bit pattern, so -0.0 and 0.0 are different values and a NaN equals itself. Dict values are
 * never null; the accessors throw std::logic_error on a type mismatch.
 **/
class GeoDictValue {
public:
    using Storage = std::variant<std::int64_t,
                                 double,
                                 std::string,
                                 std::vector<std::int64_t>,
                                 std::vector<double>,
                                 std::vector<std::string>,
                                 GeoDictConstPtr,
                                 std::vector<GeoDictConstPtr>>;

    /** @brief The int 0. */
    GeoDictValue();

    template <typename T>
        requires(std::is_integral_v<T> && !std::is_same_v<T, bool>)
    GeoDictValue(T value)
        : _v(static_cast<std::int64_t>(value))
    {
    }

    template <typename T>
        requires std::is_floating_point_v<T>
    GeoDictValue(T value)
        : _v(static_cast<double>(value))
    {
    }

    GeoDictValue(std::string value);
    GeoDictValue(std::string_view value);
    GeoDictValue(const char* value);
    GeoDictValue(std::vector<std::int64_t> value);
    GeoDictValue(std::vector<double> value);
    GeoDictValue(std::vector<std::string> value);
    /** @brief Throws std::invalid_argument on a null dict. */
    GeoDictValue(GeoDictConstPtr value);
    /** @brief Throws std::invalid_argument on a null dict. */
    GeoDictValue(std::vector<GeoDictConstPtr> value);

    GeoDictValueTypeEnum type() const noexcept
    {
        return static_cast<GeoDictValueTypeEnum>(_v.index());
    }

    const Storage& storage() const noexcept
    {
        return _v;
    }

    std::int64_t asInt() const;
    double asFloat() const;
    const std::string& asString() const;
    const std::vector<std::int64_t>& asIntArray() const;
    const std::vector<double>& asFloatArray() const;
    const std::vector<std::string>& asStringArray() const;
    const GeoDictConstPtr& asDict() const;
    const std::vector<GeoDictConstPtr>& asDictArray() const;

    bool operator==(const GeoDictValue& other) const;

    std::size_t getSizeInBytes() const;

private:
    template <typename T>
    const T& as() const;

    Storage _v;
};

/**
 * @brief An immutable map from string keys to GeoDictValue, kept sorted by key so that equal
 * dicts have one canonical form and one hash. Dicts are shared by GeoDictConstPtr; editing
 * returns a new dict.
 **/
class GeoDict {
    struct PrivateTag {
    };

public:
    using Entry = std::pair<std::string, GeoDictValue>;

    GeoDict(PrivateTag, std::vector<Entry> sortedEntries);

    /** @brief The shared empty dict. */
    static const GeoDictConstPtr& emptyDict();

    /** @brief Sorts @p entries by key; throws std::invalid_argument on a repeated key or a NaN or infinite float. */
    static GeoDictConstPtr make(std::vector<Entry> entries);

    std::size_t size() const noexcept
    {
        return _entries.size();
    }

    bool isEmpty() const noexcept
    {
        return _entries.empty();
    }

    /** @brief Sorted by key. */
    std::span<const Entry> entries() const noexcept
    {
        return _entries;
    }

    /** @brief nullptr when absent. */
    const GeoDictValue* find(std::string_view key) const;

    /** @brief A copy with @p key set to @p value; throws std::invalid_argument on a NaN or infinite float. */
    GeoDictConstPtr withValue(std::string key, GeoDictValue value) const;

    /** @brief A copy without @p key. */
    GeoDictConstPtr without(std::string_view key) const;

    /** @brief Canonical content hash: equal dicts hash equal. Never 0. */
    U64 hash() const noexcept
    {
        return _hash;
    }

    bool operator==(const GeoDict& other) const;

    std::size_t getSizeInBytes() const;

private:
    std::vector<Entry> _entries;
    U64 _hash;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoDict_h
