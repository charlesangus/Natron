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

#include "GeoDict.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>

#include "Engine/ContentHasher.h"

NATRON_NAMESPACE_ENTER

namespace {

bool
sameFloat(double a,
          double b) noexcept
{
    return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b);
}

bool
sameDict(const GeoDictConstPtr& a,
         const GeoDictConstPtr& b)
{
    return a == b || *a == *b;
}

/** @brief JSON, and so every geometry file, has no NaN or infinity, so a dict refuses them on entry rather than at the next write. */
void
checkFinite(const std::string& key,
            const GeoDictValue& value)
{
    bool finite = true;
    if (value.type() == eGeoDictValueTypeFloat) {
        finite = std::isfinite(value.asFloat());
    } else if (value.type() == eGeoDictValueTypeFloatArray) {
        const std::vector<double>& values = value.asFloatArray();
        finite = std::all_of(values.begin(), values.end(), [](double v) { return std::isfinite(v); });
    }
    if (!finite) {
        throw std::invalid_argument("the dict value '" + key + "' is NaN or infinite, which a dict cannot hold");
    }
}

void
checkNotNull(const GeoDictConstPtr& dict)
{
    if (!dict) {
        throw std::invalid_argument("GeoDictValue: null dict");
    }
}

void
appendValue(ContentHasher& hasher,
            const GeoDictValue& value)
{
    hasher.appendU64(static_cast<U64>(value.type()));
    switch (value.type()) {
    case eGeoDictValueTypeInt:
        hasher.appendI64(value.asInt());
        break;
    case eGeoDictValueTypeFloat:
        hasher.appendU64(std::bit_cast<std::uint64_t>(value.asFloat()));
        break;
    case eGeoDictValueTypeString:
        hasher.appendString(value.asString());
        break;
    case eGeoDictValueTypeIntArray: {
        const std::vector<std::int64_t>& v = value.asIntArray();
        hasher.appendU64(v.size());
        hasher.appendBytes(v.data(), v.size() * sizeof(std::int64_t));
        break;
    }
    case eGeoDictValueTypeFloatArray: {
        const std::vector<double>& v = value.asFloatArray();
        hasher.appendU64(v.size());
        hasher.appendBytes(v.data(), v.size() * sizeof(double));
        break;
    }
    case eGeoDictValueTypeStringArray:
        hasher.appendU64(value.asStringArray().size());
        for (const std::string& s : value.asStringArray()) {
            hasher.appendString(s);
        }
        break;
    case eGeoDictValueTypeDict:
        hasher.appendU64(value.asDict()->hash());
        break;
    case eGeoDictValueTypeDictArray:
        hasher.appendU64(value.asDictArray().size());
        for (const GeoDictConstPtr& d : value.asDictArray()) {
            hasher.appendU64(d->hash());
        }
        break;
    }
}

struct EntryKeyLess {
    bool operator()(const GeoDict::Entry& entry,
                    std::string_view key) const noexcept
    {
        return std::string_view(entry.first) < key;
    }
};

} // namespace

// ---------------------------------------------------------------------------------------------
// GeoDictValue

GeoDictValue::GeoDictValue()
    : _v(std::int64_t(0))
{
}

GeoDictValue::GeoDictValue(std::string value)
    : _v(std::move(value))
{
}

GeoDictValue::GeoDictValue(std::string_view value)
    : _v(std::string(value))
{
}

GeoDictValue::GeoDictValue(const char* value)
    : _v(std::string(value))
{
}

GeoDictValue::GeoDictValue(std::vector<std::int64_t> value)
    : _v(std::move(value))
{
}

GeoDictValue::GeoDictValue(std::vector<double> value)
    : _v(std::move(value))
{
}

GeoDictValue::GeoDictValue(std::vector<std::string> value)
    : _v(std::move(value))
{
}

GeoDictValue::GeoDictValue(GeoDictConstPtr value)
{
    checkNotNull(value);
    _v = std::move(value);
}

GeoDictValue::GeoDictValue(std::vector<GeoDictConstPtr> value)
{
    for (const GeoDictConstPtr& d : value) {
        checkNotNull(d);
    }
    _v = std::move(value);
}

template <typename T>
const T&
GeoDictValue::as() const
{
    const T* v = std::get_if<T>(&_v);
    if (!v) {
        throw std::logic_error("GeoDictValue: value type does not match");
    }

    return *v;
}

std::int64_t
GeoDictValue::asInt() const
{
    return as<std::int64_t>();
}

double
GeoDictValue::asFloat() const
{
    return as<double>();
}

const std::string&
GeoDictValue::asString() const
{
    return as<std::string>();
}

const std::vector<std::int64_t>&
GeoDictValue::asIntArray() const
{
    return as<std::vector<std::int64_t>>();
}

const std::vector<double>&
GeoDictValue::asFloatArray() const
{
    return as<std::vector<double>>();
}

const std::vector<std::string>&
GeoDictValue::asStringArray() const
{
    return as<std::vector<std::string>>();
}

const GeoDictConstPtr&
GeoDictValue::asDict() const
{
    return as<GeoDictConstPtr>();
}

const std::vector<GeoDictConstPtr>&
GeoDictValue::asDictArray() const
{
    return as<std::vector<GeoDictConstPtr>>();
}

bool
GeoDictValue::operator==(const GeoDictValue& other) const
{
    if (_v.index() != other._v.index()) {
        return false;
    }
    switch (type()) {
    case eGeoDictValueTypeInt:
        return asInt() == other.asInt();
    case eGeoDictValueTypeFloat:
        return sameFloat(asFloat(), other.asFloat());
    case eGeoDictValueTypeString:
        return asString() == other.asString();
    case eGeoDictValueTypeIntArray:
        return asIntArray() == other.asIntArray();
    case eGeoDictValueTypeFloatArray:
        return std::equal(asFloatArray().begin(), asFloatArray().end(), other.asFloatArray().begin(), other.asFloatArray().end(), sameFloat);
    case eGeoDictValueTypeStringArray:
        return asStringArray() == other.asStringArray();
    case eGeoDictValueTypeDict:
        return sameDict(asDict(), other.asDict());
    case eGeoDictValueTypeDictArray:
        return std::equal(asDictArray().begin(), asDictArray().end(), other.asDictArray().begin(), other.asDictArray().end(), sameDict);
    }

    return false;
}

std::size_t
GeoDictValue::getSizeInBytes() const
{
    std::size_t bytes = sizeof(GeoDictValue);
    switch (type()) {
    case eGeoDictValueTypeInt:
    case eGeoDictValueTypeFloat:
        break;
    case eGeoDictValueTypeString:
        bytes += asString().capacity();
        break;
    case eGeoDictValueTypeIntArray:
        bytes += asIntArray().capacity() * sizeof(std::int64_t);
        break;
    case eGeoDictValueTypeFloatArray:
        bytes += asFloatArray().capacity() * sizeof(double);
        break;
    case eGeoDictValueTypeStringArray:
        for (const std::string& s : asStringArray()) {
            bytes += sizeof(std::string) + s.capacity();
        }
        break;
    case eGeoDictValueTypeDict:
        bytes += asDict()->getSizeInBytes();
        break;
    case eGeoDictValueTypeDictArray:
        for (const GeoDictConstPtr& d : asDictArray()) {
            bytes += sizeof(GeoDictConstPtr) + d->getSizeInBytes();
        }
        break;
    }

    return bytes;
}

// ---------------------------------------------------------------------------------------------
// GeoDict

GeoDict::GeoDict(PrivateTag,
                 std::vector<Entry> sortedEntries)
    : _entries(std::move(sortedEntries))
{
    ContentHasher hasher;
    hasher.appendU64(_entries.size());
    for (const Entry& entry : _entries) {
        hasher.appendString(entry.first);
        appendValue(hasher, entry.second);
    }
    _hash = hasher.finalize();
}

const GeoDictConstPtr&
GeoDict::emptyDict()
{
    static const GeoDictConstPtr empty = std::make_shared<GeoDict>(PrivateTag(), std::vector<Entry>());

    return empty;
}

GeoDictConstPtr
GeoDict::make(std::vector<Entry> entries)
{
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.first < b.first; });
    const auto repeated = std::adjacent_find(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.first == b.first; });
    if (repeated != entries.end()) {
        throw std::invalid_argument("GeoDict: repeated key '" + repeated->first + "'");
    }
    for (const Entry& entry : entries) {
        checkFinite(entry.first, entry.second);
    }

    return std::make_shared<GeoDict>(PrivateTag(), std::move(entries));
}

const GeoDictValue*
GeoDict::find(std::string_view key) const
{
    const auto it = std::lower_bound(_entries.begin(), _entries.end(), key, EntryKeyLess());
    if (it == _entries.end() || it->first != key) {
        return nullptr;
    }

    return &it->second;
}

GeoDictConstPtr
GeoDict::withValue(std::string key,
                   GeoDictValue value) const
{
    checkFinite(key, value);
    std::vector<Entry> entries = _entries;
    const auto it = std::lower_bound(entries.begin(), entries.end(), std::string_view(key), EntryKeyLess());
    if (it != entries.end() && it->first == key) {
        it->second = std::move(value);
    } else {
        entries.emplace(it, std::move(key), std::move(value));
    }

    return std::make_shared<GeoDict>(PrivateTag(), std::move(entries));
}

GeoDictConstPtr
GeoDict::without(std::string_view key) const
{
    std::vector<Entry> entries = _entries;
    const auto it = std::lower_bound(entries.begin(), entries.end(), key, EntryKeyLess());
    if (it != entries.end() && it->first == key) {
        entries.erase(it);
    }

    return std::make_shared<GeoDict>(PrivateTag(), std::move(entries));
}

bool
GeoDict::operator==(const GeoDict& other) const
{
    return _hash == other._hash && _entries == other._entries;
}

std::size_t
GeoDict::getSizeInBytes() const
{
    std::size_t bytes = sizeof(GeoDict);
    for (const Entry& entry : _entries) {
        bytes += sizeof(std::string) + entry.first.capacity() + entry.second.getSizeInBytes();
    }

    return bytes;
}

NATRON_NAMESPACE_EXIT
