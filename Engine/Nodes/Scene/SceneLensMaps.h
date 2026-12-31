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

#ifndef Engine_Nodes_Scene_SceneLensMaps_h
#define Engine_Nodes_Scene_SceneLensMaps_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Transform/LensModels.h"
#include "Engine/OverlayPointMap.h"
#include "Global/GlobalDefines.h"

// Free of USD, so that image nodes can load the maps of a scene lens.

NATRON_NAMESPACE_ENTER

namespace SceneLens {
struct LensSample;
}

/**
 * @brief The maps of a lens that has them (SceneLens::LensSample::hasMap()), loaded as STMaps in
 * the convention of SceneLensMapBake: the texel whose centre is (x, y), in full-resolution pixels
 * of the map's format, holds in red and green the position it reads normalised over the format,
 * (0, 0) being the format's bottom left, and in blue 0. Alpha is 1 where the texel has a position
 * and 0 where it has none, the outside of the lens, where red and green still hold the position the
 * texels around lead to. The format is the map's display window, the
 * lens's reference format, and the texels cover its data window, overscan included.
 *
 * The undistort map lives in undistorted space and holds distorted plate positions; the
 * redistort map lives in distorted space and holds undistorted positions. An IDistort map's
 * displacements, in reference pixels times the lens's idistortScale, are added to the texel's
 * centre. A direction the lens has no map for is the numerical inverse of the other one, at its
 * resolution, over the format grown to the positions that map holds.
 *
 * natron:// maps are live images, rendered through LiveTextureStore from the scene's live
 * textures; any other path is an image file read through OpenImageIO, whose alpha is 1 where the
 * file has none.
 *
 * Loaded maps are kept by path, map type and IDistort scale, so they are loaded once until they
 * fall out of the cache. MT-safe; concurrent loads of one map share one load.
 **/
namespace SceneLensMaps {
enum Direction {
    eDirectionUndistort = 0,
    eDirectionRedistort
};

/// How a lens's maps hold positions.
enum MapType {
    // Red and green hold positions normalised over the reference format.
    eMapTypeSTMap = 0,
    // Red and green hold displacements from the pixel's centre in reference pixels, times idistortScale.
    eMapTypeIDistort
};

/// The maps of one lens sample.
struct Request {
    // The asset paths of SceneLens::LensSample; an empty one is a direction without a map.
    std::string undistortMap;
    std::string redistortMap;
    MapType mapType = eMapTypeSTMap;
    double idistortScale = 1.;
    // The lens's own; at 1, which a lens that says nothing has, the map's applies.
    double pixelAspectRatio = 1.;
    // The frame natron:// maps are rendered at, and the scene's live textures that render them.
    double frame = 0.;
    LiveTextureSourceList liveTextures;
};

/// The request of a sample's maps, read at frame from a scene with liveTextures.
Request makeRequest(const SceneLens::LensSample& sample,
                    double frame,
                    const LiveTextureSourceList& liveTextures);

/// One direction of a lens's maps.
struct Map {
    // window.window's texels, rows bottom-up, never null.
    LiveTextureBufferConstPtr buffer;
    // format is the map's format, window the region its texels cover.
    LiveTextureWindow window;
    // Whether it was solved from the other direction's map.
    bool inverted = false;
};

typedef std::shared_ptr<const Map> MapConstPtr;

enum Status {
    eStatusLoaded = 0,
    // *error says why.
    eStatusFailed,
    // aborted returned true: nothing is kept, and a later load starts over.
    eStatusAborted
};

/**
 * @brief The @p direction map of @p request, loaded or inverted on the calling thread, which
 * should not be the main thread, where a natron:// map is never rendered. @p aborted is called on
 * the calling thread only, between bands of texels and while waiting for another thread loading
 * the same map; once it returns true the load stops. Fails, with *error set, when the request has
 * no map, a file or URI cannot be read, or the map holds no position anywhere. *map is set only
 * when loaded.
 **/
Status load(const Request& request,
            Direction direction,
            const std::function<bool()>& aborted,
            MapConstPtr* map,
            std::string* error) WARN_UNUSED_RETURN;

/// The @p direction map of @p request when it is loaded already, else null. Any thread.
MapConstPtr findLoaded(const Request& request,
                       Direction direction);

/**
 * @brief Has every one of @p maps loaded in the background for the overlay of @p owner, whose node
 * emits overlayMapChanged when done: OverlayMapFetch::load(), to be called when findLoaded() lacks
 * one of them. *loaded is set with eMapped only, to the maps in the order of @p maps: together they
 * may be more than the cache keeps, so findLoaded() may still lack one.
 **/
OverlayPointMap::Result loadForOverlay(const EffectInstancePtr& owner,
                                       const std::vector<std::pair<Request, Direction>>& maps,
                                       std::vector<MapConstPtr>* loaded) WARN_UNUSED_RETURN;

/**
 * @brief The region the format of a map of @p request spans, @p window being that map's, for a
 * lens over @p aperture. Like a lens's reference size, the format spans the aperture's width; its
 * height keeps the format's own aspect ratio, centred, so a map never stretches the lens. It is
 * @p aperture itself when the aspects agree within 0.1%.
 **/
LensModels::Frame getFormatFrame(const Request& request,
                                 const LiveTextureWindow& window,
                                 const LensModels::Frame& aperture);

/// Names what loading @p request reads: equal for two requests that one load serves. A file's names
/// its stamp but no frame; only a natron:// map's names the frame it is rendered at.
std::string getLoadKey(const Request& request);

/// Whether @p path names a live image rather than a file.
bool isLiveUri(const std::string& path);

/// @p value as a pixel coordinate; false when it is not finite or no int holds it.
bool toPixel(double value,
             int* pixel) WARN_UNUSED_RETURN;

/// Whether two requests read the same maps the same way. Their frames may differ: a live image's
/// URI names it by its content.
bool isSameLens(const Request& a,
                const Request& b);

/// Gives every texel of @p buffer whose red or green is NaN, which must have alpha 0, the position
/// its neighbours lead to, so that linear filtering and differences between texels read a smooth
/// map up to the last texel with a position. False when @p aborted ended it early.
bool extendPositions(const std::function<bool()>& aborted,
                     LiveTextureBuffer* buffer) WARN_UNUSED_RETURN;

/// Counts the clearCache() calls, for what was learned from a map to go with it.
std::uint64_t getCacheGeneration();

/// Forgets every loaded map; maps held elsewhere stay valid.
void clearCache();
} // namespace SceneLensMaps

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneLensMaps_h
