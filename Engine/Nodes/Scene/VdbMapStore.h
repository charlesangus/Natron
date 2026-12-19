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

#ifndef Engine_Nodes_Scene_VdbMapStore_h
#define Engine_Nodes_Scene_VdbMapStore_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/GlobalDefines.h"
#include "Global/Macros.h"

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/GeoDetail.h"

/**
 * A VDB grid made in the node graph and fed to a material builder is named in the material by
 * natronvdb://<node>/<grid>?v=<version>: <node> is the fully qualified name of the node feeding the
 * builder, <grid> the grid's name and <version> 16 lowercase hex digits of a hash of the grid's
 * content and name, so that a changed grid gets a new URI. Version 0 is never stored: it names a
 * grid that could not be had.
 **/
#define kVdbMapScheme "natronvdb"

NATRON_NAMESPACE_ENTER

/**
 * @brief The grids natronvdb:// URIs name, for a renderer's material filter or an export to turn
 * into a .vdb file. The store keeps no grid alive: an entry lasts while something else holds its
 * grid, such as a layer that names it or a filter that handed out its file, so that a
 * grid no layer names any more does not stay in memory for the session.
 **/
class VdbMapStore {
public:
    static VdbMapStore& instance();

    // <node> and <grid> are percent-encoded, so that neither a '/' nor a "?v=" in them is read
    // as a separator.
    static std::string makeUri(const std::string& nodeName,
                               const std::string& gridName,
                               U64 version);

    // Splits a natronvdb:// URI into its decoded parts; false when uri is not one.
    static bool parseUri(const std::string& uri,
                         std::string* nodeName,
                         std::string* gridName,
                         U64* version);

    // The version of a grid stored as name: never 0. Hashes the grid unless it has been already.
    static U64 gridVersion(const GeoVDBGrid& grid,
                           const std::string& name);

    // Stores grid under uri unless a grid is still held there, and returns the stored one: an
    // evaluation racing another hands its layer the grid the store serves, not an equal copy.
    GeoVDBGridConstPtr insert(const std::string& uri,
                              const GeoVDBGridConstPtr& grid,
                              const std::string& name);

    // False when the store does not hold uri.
    bool find(const std::string& uri,
              GeoVDBGridConstPtr* grid,
              std::string* name) const;

    // The URIs of the grids still held.
    std::vector<std::string> heldUris() const;

    void clear();

private:
    struct Entry {
        std::weak_ptr<const GeoVDBGrid> grid;
        std::string name;
    };

    mutable std::mutex _mutex;
    std::map<std::string, Entry> _entries;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_VdbMapStore_h
