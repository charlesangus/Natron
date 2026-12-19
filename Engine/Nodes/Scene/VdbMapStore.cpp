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

#include "VdbMapStore.h"

#include <algorithm>
#include <cstdio>
#include <iterator>

#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoVDB.h"

NATRON_NAMESPACE_ENTER

namespace {
const char* const kUriPrefix = kVdbMapScheme "://";
const char* const kVersionQuery = "?v=";

bool
keptAsIs(char c)
{
    return ((c >= 'A') && (c <= 'Z')) || ((c >= 'a') && (c <= 'z')) || ((c >= '0') && (c <= '9')) || (c == '.') || (c == '_') || (c == '-');
}

std::string
encoded(const std::string& component)
{
    static const char* const hex = "0123456789ABCDEF";
    std::string out;

    for (const char c : component) {
        if (keptAsIs(c)) {
            out += c;
        } else {
            const unsigned char byte = (unsigned char)c;
            out += '%';
            out += hex[byte >> 4];
            out += hex[byte & 0xF];
        }
    }

    return out;
}

int
hexDigit(char c)
{
    if ((c >= '0') && (c <= '9')) {
        return c - '0';
    }
    if ((c >= 'A') && (c <= 'F')) {
        return c - 'A' + 10;
    }
    if ((c >= 'a') && (c <= 'f')) {
        return c - 'a' + 10;
    }

    return -1;
}

bool
decoded(const std::string& component,
        std::string* out)
{
    out->clear();
    for (std::size_t i = 0; i < component.size(); ++i) {
        if (component[i] != '%') {
            out->push_back(component[i]);
            continue;
        }
        const int high = (i + 2 < component.size()) ? hexDigit(component[i + 1]) : -1;
        const int low = (high < 0) ? -1 : hexDigit(component[i + 2]);
        if (low < 0) {
            return false;
        }
        out->push_back((char)((high << 4) | low));
        i += 2;
    }

    return true;
}
} // anonymous namespace

VdbMapStore&
VdbMapStore::instance()
{
    static VdbMapStore store;

    return store;
}

std::string
VdbMapStore::makeUri(const std::string& nodeName,
                     const std::string& gridName,
                     U64 version)
{
    char hex[17];

    std::snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)version);

    return kUriPrefix + encoded(nodeName) + "/" + encoded(gridName) + kVersionQuery + hex;
}

bool
VdbMapStore::parseUri(const std::string& uri,
                      std::string* nodeName,
                      std::string* gridName,
                      U64* version)
{
    const std::string prefix(kUriPrefix);
    if (uri.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    const std::string::size_type slash = uri.find('/', prefix.size());
    const std::string::size_type query = uri.find(kVersionQuery, prefix.size());
    if ((slash == std::string::npos) || (query == std::string::npos) || (query < slash)) {
        return false;
    }
    const std::string digits = uri.substr(query + std::string(kVersionQuery).size());
    if (digits.empty() || (digits.size() > 16) || !std::all_of(digits.begin(), digits.end(), [](char c) { return hexDigit(c) >= 0; })) {
        return false;
    }
    *version = (U64)std::stoull(digits, nullptr, 16);

    return decoded(uri.substr(prefix.size(), slash - prefix.size()), nodeName) && decoded(uri.substr(slash + 1, query - slash - 1), gridName);
}

U64
VdbMapStore::gridVersion(const GeoVDBGrid& grid,
                         const std::string& name)
{
    ContentHasher hasher;

    hasher.appendU64(grid.contentHash());
    hasher.appendString(name);
    const U64 version = hasher.finalize();

    return (version == 0) ? 1 : version;
}

GeoVDBGridConstPtr
VdbMapStore::insert(const std::string& uri,
                    const GeoVDBGridConstPtr& grid,
                    const std::string& name)
{
    if (!grid) {
        return grid;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    for (std::map<std::string, Entry>::iterator it = _entries.begin(); it != _entries.end();) {
        it = it->second.grid.expired() ? _entries.erase(it) : std::next(it);
    }
    const std::map<std::string, Entry>::const_iterator found = _entries.find(uri);
    if (found != _entries.end()) {
        if (const GeoVDBGridConstPtr held = found->second.grid.lock()) {
            return held;
        }
    }
    _entries[uri] = Entry { grid, name };

    return grid;
}

bool
VdbMapStore::find(const std::string& uri,
                  GeoVDBGridConstPtr* grid,
                  std::string* name) const
{
    GeoVDBGridConstPtr held;
    std::lock_guard<std::mutex> lock(_mutex);
    const std::map<std::string, Entry>::const_iterator found = _entries.find(uri);

    if (found == _entries.end()) {
        return false;
    }
    held = found->second.grid.lock();
    if (!held) {
        return false;
    }
    *grid = held;
    *name = found->second.name;

    return true;
}

std::vector<std::string>
VdbMapStore::heldUris() const
{
    std::vector<std::string> uris;
    std::lock_guard<std::mutex> lock(_mutex);

    for (const std::pair<const std::string, Entry>& entry : _entries) {
        if (!entry.second.grid.expired()) {
            uris.push_back(entry.first);
        }
    }

    return uris;
}

void
VdbMapStore::clear()
{
    std::lock_guard<std::mutex> lock(_mutex);

    _entries.clear();
}

NATRON_NAMESPACE_EXIT
