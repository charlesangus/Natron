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

#ifndef Engine_Nodes_Scene_SceneLensMapBake_h
#define Engine_Nodes_Scene_SceneLensMapBake_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <mutex>
#include <string>

#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Transform/LensModels.h"
#include "Engine/RectI.h"
#include "Global/GlobalDefines.h"

// Free of USD, like LiveTextureStore.

NATRON_NAMESPACE_ENTER

/**
 * @brief The undistort map of a lens, baked on the CPU from its model and served as a live texture,
 * for shaders that sample a projection through the lens.
 *
 * The map is LensDistortion's Undistort STMap: the texel whose centre is the undistorted plate
 * position (x, y), in full-resolution pixels of the plate's format, holds in red and green where
 * the lens puts that point on the plate, normalised over the format, and in alpha 1 where that
 * lies inside the format; a texel the lens has no distorted position for is 0 throughout.
 * Texture coordinates 0 to 1 span the format, and the texture holds the format grown to the
 * lens's undistorted bounds (LiveTextureWindow), so a shader reaches the plate's whole edge.
 **/
namespace SceneLensMapBake {
// The node and layer names of the maps' natron:// URIs.
#define kSceneLensMapUriNode "lensMap"
#define kSceneLensMapUriLayer "undistort"

struct Request {
    LensModels::Model model = LensModels::Model();
    // The plate's format in full-resolution pixels and its pixel aspect ratio.
    LensModels::Frame frame = LensModels::Frame();
    LiveTextureWindow window;
};

/**
 * @brief The request for model over the plate's format: the window is the format grown to the
 * model's undistorted bounds. False, with *error set, when the model is not valid or the bounds
 * are not finite or do not fit in pixel coordinates.
 **/
bool makeRequest(const LensModels::Model& model,
                 const RectI& format,
                 double pixelAspectRatio,
                 Request* request,
                 std::string* error) WARN_UNUSED_RETURN;

// A digest of everything the map's texels depend on.
U64 getHash(const Request& request);

// The URI the map is served under, the same for every request with the same hash.
std::string getUri(const Request& request);

/**
 * @brief Bakes the map. aborted is called on the calling thread only, between bands of rows;
 * once it returns true the bake stops and returns null with *error empty. Null with *error set
 * when the map does not fit in memory.
 **/
LiveTextureBufferConstPtr bake(const Request& request,
                               const std::function<bool()>& aborted,
                               std::string* error);

/**
 * @brief True on a thread that may bake: not the main thread, which must never wait on one.
 **/
bool mayBakeOnThisThread();

/**
 * @brief The map one consumer serves. Serving a new map releases the one it served before, which
 * leaves the store once no other slot serves it, so an animated lens keeps one map per consumer.
 * MT-safe.
 **/
class Slot {
public:
    enum ResultEnum {
        eResultServed = 0,
        eResultAborted,
        eResultFailed
    };

    Slot() = default;
    ~Slot();
    Slot(const Slot&) = delete;
    Slot& operator=(const Slot&) = delete;

    /**
     * @brief Puts the request's map in the LiveTextureStore under getUri(request): taken from the
     * store, or from this slot when the store dropped it, and baked only when neither holds it.
     * The bake runs on the calling thread, with aborted as bake() takes it.
     **/
    ResultEnum serve(const Request& request,
                     const std::function<bool()>& aborted,
                     std::string* error);

    // The URI served last, empty before the first.
    std::string getUri() const;

    // Releases the map served last.
    void clear();

private:
    mutable std::mutex _lock;
    std::string _uri;
    LiveTextureBufferConstPtr _buffer;
};
} // namespace SceneLensMapBake

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneLensMapBake_h
