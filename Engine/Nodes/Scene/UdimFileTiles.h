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

#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

/**
 * @brief The tiles of a UDIM texture on disk: nothing declares which tiles a file set has, so they
 * are what the files matching its path are.
 **/
struct UdimFileTiles {
    // The tiles USD finds, from 1001 to LiveTextureSource::kLastUsdUdimTile, in increasing order.
    std::vector<int> found;
    // The tiles from 1001 to the highest of found that have no file, in increasing order.
    std::vector<int> gaps;
    // The tiles with a file above LiveTextureSource::kLastUsdUdimTile, which USD never looks for, in
    // increasing order. Only found when the token is in the file name, not in a directory's.
    std::vector<int> beyond;

    // found and gaps together, in increasing order: the tiles a renderer is to lay out.
    std::vector<int> laidOut() const;
};

/**
 * @brief The tiles on disk of path, a resolved path holding "<UDIM>". A path without the token, or
 * a relative one, has none. Reads the file system on each call.
 **/
UdimFileTiles listUdimFileTiles(const std::string& path);

// tiles as "1001, 1002, 1003", as the live-texture warnings list them.
std::string joinUdimTiles(const std::vector<int>& tiles);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_UdimFileTiles_h
