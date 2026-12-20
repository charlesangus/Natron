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

#ifndef Engine_Nodes_Scene_VdbMapSceneIndex_h
#define Engine_Nodes_Scene_VdbMapSceneIndex_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/GlobalDefines.h"
#include "Global/Macros.h"

#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_VDBMAPSCENEINDEX_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/usd/sdf/path.h>
#ifdef NATRON_VDBMAPSCENEINDEX_RESTORE_EMIT
#undef NATRON_VDBMAPSCENEINDEX_RESTORE_EMIT
#define emit
#endif

#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What lets MoonRay's OpenVdbMap read a natronvdb:// grid (VdbMapStore.h): MoonRay renders
 * in another process and opens a map's texture by path, so the MoonRay material filter sets the
 * texture to the grid's content-addressed file in the VDB disk cache (geoEnsureVDBFile()). A
 * string-typed texture gets the path, an asset keeps its URI with the path resolved.
 *
 * With no file to give, as for a grid the store does not hold, the filter removes the map and
 * writes its default_value onto the inputs it fed.
 **/
namespace VdbMapSceneIndex {
/**
 * The cache evicts files by last use, so each filtered network marks the files its maps read and
 * the one before each, which a frame's render can still be reading while the next frame's
 * network is filtered. The grids are held too, so that a file evicted all the same is written
 * again at the next filtering.
 **/
class VdbMapHolds {
public:
    // The file of uri for the map node of prim, empty when there is none.
    std::string get(const PXR_NS::SdfPath& prim,
                    const PXR_NS::TfToken& node,
                    const std::string& uri);

    // Lets go of the grids held for the materials at and under paths.
    void forget(const PXR_NS::SdfPathVector& paths);

private:
    typedef std::pair<PXR_NS::SdfPath, PXR_NS::TfToken> Key;

    struct Held {
        std::string uri;
        std::string name;
        std::string path;
        GeoVDBGridConstPtr grid;
    };

    struct Generations {
        Held current;
        Held previous;
    };

    std::mutex _mutex;
    std::map<Key, Generations> _holds;
};

// Gives every natronvdb:// map of network its file, as above.
void filterNetwork(PXR_NS::HdMaterialNetworkInterface* network,
                   VdbMapHolds& holds);
} // namespace VdbMapSceneIndex

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_VdbMapSceneIndex_h
