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

#ifndef Engine_Nodes_Scene_LiveTextureSceneIndex_h
#define Engine_Nodes_Scene_LiveTextureSceneIndex_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/GlobalDefines.h"
#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_LIVETEXTURESCENEINDEX_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/usd/sdf/path.h>
#ifdef NATRON_LIVETEXTURESCENEINDEX_RESTORE_EMIT
#undef NATRON_LIVETEXTURESCENEINDEX_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_ENTER

namespace VdbMapSceneIndex {
class VdbMapHolds;
}

/**
 * @brief What lets Cycles and MoonRay read a natron:// texture: neither goes through Ar for textures,
 * both hand the resolved path of a texture node's file to OIIO. A material filter sets that path to the
 * texture's file in shared memory, leaving the asset as authored (a file typed as a string gets the
 * path itself), and Storm, which reads the asset
 * through its resolver, never sees it. The texture nodes are UsdUVTexture and the renderers' own image
 * nodes a material builder feeds images to.
 *
 * Neither delegate honours a UsdUVTexture's fallback either: with no file to give, the filter removes
 * the texture node and writes kLiveTextureMissingColour onto the inputs it fed, magenta in both.
 *
 * MoonRay's filter also gives its VDB maps their files (VdbMapSceneIndex.h). MoonRay's vectorized
 * MaterialX image shaders cannot read a UDIM file, so the filter expands such an image node into one
 * per tile, as for Storm, with the node's default wherever no tile is; with no tile on disk at
 * all, the image node gives way to the missing colour.
 *
 * Storm's filter only sees to UDIM files on disk: with no tile on disk, Storm would draw the texture
 * node's fallback, black by default, so the filter writes the missing colour in its place. Storm's
 * MaterialX shaders cannot sample a UDIM set, so a MaterialX image or tiledimage node reading one
 * becomes an image node per tile on disk and the nodes choosing the tile under the texture
 * coordinates; with more tiles than the material has texture units left for, it gets the missing
 * colour instead.
 *
 * Every filter also names a texture file on disk that was reloaded by another spelling of its path,
 * for the renderer to read it again (reloadTextures()).
 **/
namespace LiveTextureSceneIndex {
class TextureHolds;
class TextureReads;
class UdimFiles;

void registerSceneIndices();

/**
 * @brief Collects the renderInstanceIds of the scene indices applying these filters that are built
 * on this thread while it lives, for reloadTextures(). Scopes nest; the innermost collects.
 **/
class EngineScope {
public:
    EngineScope();
    ~EngineScope();

    EngineScope(const EngineScope&) = delete;
    EngineScope& operator=(const EngineScope&) = delete;

    const std::vector<std::string>& instanceIds() const
    {
        return _instanceIds;
    }

    /**
     * @brief Adds renderInstanceId to the innermost scope on this thread, if there is one.
     **/
    static void noteInstance(const std::string& renderInstanceId);

private:
    EngineScope* _previous;
    std::vector<std::string> _instanceIds;
};

/**
 * @brief Has the scene indices of renderInstanceIds dirty the materials reading a file that
 * FileStampRegistry::noteReload() was told of since they were filtered. Filtered again, those
 * name the file by another spelling of its path, which every renderer loads as a file it has not
 * seen, as it would a changed path: each keeps what it loaded by path for as long as a material
 * names it. Call outside any sync of the engines they belong to.
 **/
void reloadTextures(const std::vector<std::string>& renderInstanceIds);

/**
 * @brief Gives the texture units a fragment shader has on the GPU Storm draws with, from which the
 * tiles a Storm MaterialX material can bind are known; until it is called, GL's guaranteed 16.
 * MT-safe.
 **/
void setStormTextureImageUnits(int units);

/**
 * @brief The filter one scene index applies, whose copies share what it holds: every file it hands
 * out, and the one before it, because both renderers can close a file and open it again mid-render.
 *
 * Cycles' filter also turns every UsdTransform2d into the Cycles node doing the same, since hdCycles
 * has no mapping of its own for one, and has a live texture read as it is: as raw data, the pixels
 * being in the working space already, and with its alpha a channel of its own, so the colour is the
 * straight colour the file holds whether or not the alpha is used. It also gives a UDIM file on disk
 * the tiles Cycles is to load, which hdCycles leaves to be authored: those on disk, or the missing
 * colour for the whole texture when none is on disk.
 **/
class MaterialFilter {
public:
    enum RendererEnum {
        eRendererStorm,
        eRendererCycles,
        eRendererMoonRay
    };

    explicit MaterialFilter(RendererEnum renderer);

    void operator()(PXR_NS::HdMaterialNetworkInterface* network) const;

    /**
     * @brief Lets go of the files held for the materials at and under paths, which the scene no
     * longer has. The delegate can read them until it syncs the removal, so they go at the next call,
     * or with the filter.
     **/
    void forget(const PXR_NS::SdfPathVector& paths) const;

    /**
     * @brief The materials reading a file reloaded (FileStampRegistry::noteReload()) since the
     * filter last saw them. MT-safe.
     **/
    PXR_NS::SdfPathVector reloadedMaterials() const;

private:
    std::shared_ptr<TextureHolds> _holds;
    std::shared_ptr<VdbMapSceneIndex::VdbMapHolds> _vdbHolds;
    std::shared_ptr<UdimFiles> _udimFiles;
    std::shared_ptr<TextureReads> _reads;
    RendererEnum _renderer;
};

MaterialFilter makeMaterialFilter();
MaterialFilter makeCyclesMaterialFilter();
MaterialFilter makeStormMaterialFilter();
} // namespace LiveTextureSceneIndex

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_LiveTextureSceneIndex_h
