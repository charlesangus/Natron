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

#include <cstdio>
#include <iterator>

#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoVDB.h"

NATRON_NAMESPACE_ENTER

namespace {
const std::size_t kVersionsKept = 2;

std::string
unversioned(const std::string& uri)
{
    const std::string::size_type query = uri.rfind("?v=");

    return (query == std::string::npos) ? uri : uri.substr(0, query);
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

    return std::string(kVdbMapScheme "://") + nodeName + "/" + gridName + "?v=" + hex;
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

void
VdbMapStore::insert(const std::string& uri,
                    const GeoVDBGridConstPtr& grid,
                    const std::string& name)
{
    if (!grid) {
        return;
    }
    std::list<Entry> dropped;
    std::lock_guard<std::mutex> lock(_mutex);
    std::list<Entry>& versions = _entries[unversioned(uri)];
    for (std::list<Entry>::iterator it = versions.begin(); it != versions.end(); ++it) {
        if (it->uri == uri) {
            versions.splice(versions.begin(), versions, it);

            return;
        }
    }
    versions.push_front(Entry { uri, grid, name });
    while (versions.size() > kVersionsKept) {
        dropped.splice(dropped.end(), versions, std::prev(versions.end()));
    }
}

bool
VdbMapStore::find(const std::string& uri,
                  GeoVDBGridConstPtr* grid,
                  std::string* name) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    const std::map<std::string, std::list<Entry>>::const_iterator found = _entries.find(unversioned(uri));

    if (found == _entries.end()) {
        return false;
    }
    for (const Entry& entry : found->second) {
        if (entry.uri == uri) {
            *grid = entry.grid;
            *name = entry.name;

            return true;
        }
    }

    return false;
}

void
VdbMapStore::clear()
{
    std::map<std::string, std::list<Entry>> dropped;
    std::lock_guard<std::mutex> lock(_mutex);

    dropped.swap(_entries);
}

NATRON_NAMESPACE_EXIT
