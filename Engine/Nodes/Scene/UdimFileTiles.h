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

#ifndef Engine_Nodes_Scene_UdimFileTiles_h
#define Engine_Nodes_Scene_UdimFileTiles_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The tiles of a UDIM texture on disk: nothing declares which tiles a file set has, so they
 * are what the files matching its path are.
 **/
struct UdimFileTiles {
    // The tiles USD finds, from 1001 to LiveTextureSource::kLastUsdUdimTile, in increasing order.
    std::vector<int> found;
    // The file USD resolved for each of found, in the same order.
    std::vector<std::string> files;
    // The tiles from 1001 to the highest of found that have no file, in increasing order.
    std::vector<int> gaps;
    // The tiles with a file above LiveTextureSource::kLastUsdUdimTile, which USD never looks for, in
    // increasing order. Only found when the token is in the file name, not in a directory's.
    std::vector<int> beyond;

    // found and gaps together, in increasing order: every tile from 1001 to the highest found.
    std::vector<int> laidOut() const;
};

/**
 * @brief The tiles on disk of path, a path holding "<UDIM>"; a path without the token has none. A
 * relative path is anchored as USD anchors an asset path: to anchor, the layer authoring it, as
 * UsdShadeUdimUtils::ResolveUdimTilePaths() does, or with no anchor to the working directory, where
 * the asset resolver looks for an unanchored path. The tiles above the ones USD looks for are listed
 * from the directory USD found the others in, or the anchored path's when it found none. Reads the
 * file system on each call.
 **/
UdimFileTiles listUdimFileTiles(const std::string& path,
                                const PXR_NS::SdfLayerHandle& anchor = PXR_NS::SdfLayerHandle());

/**
 * @brief listUdimFileTiles() remembered per path and anchor, so that a material filtered on every
 * read of its network does not read the disk each time. A listing is read again once the directory
 * whose entries name the tiles has changed since, or when it changed too recently for its time to
 * tell. A tile added inside a directory the token names is not seen until clear(). MT-safe.
 **/
class UdimFileTilesCache {
public:
    UdimFileTiles get(const std::string& path,
                      const PXR_NS::SdfLayerHandle& anchor = PXR_NS::SdfLayerHandle());

    void clear();

private:
    struct Entry {
        UdimFileTiles tiles;
        std::filesystem::file_time_type stamp;
    };

    std::mutex _mutex;
    std::map<std::string, Entry> _entries;
};

// tiles as "1001, 1002, 1003", as the live-texture warnings list them.
std::string joinUdimTiles(const std::vector<int>& tiles);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_UdimFileTiles_h
