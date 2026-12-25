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

#include <chrono>
#include <functional>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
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
 * lies inside the request's coverage: the format when the projection crops to it, else the
 * plate's data window. A texel the lens has no distorted position for has alpha 0 and the
 * position the texels around it lead to. Texture coordinates 0 to 1 span the format, and the
 * texture holds the coverage grown to the lens's undistorted bounds of it and a texel around them
 * (LiveTextureWindow), so a shader reaches the covered region's whole edge.
 *
 * A lens-map LiveTextureSource carries the requests, and LiveTextureStore::prepare() bakes them as
 * it renders other live textures.
 **/
namespace SceneLensMapBake {
// The node and layer names of the maps' natron:// URIs.
#define kSceneLensMapUriNode "lensMap"
#define kSceneLensMapUriLayer "undistort"

/**
 * @brief The region of the plate a distorted position must fall in to count as on it, normalised
 * over the plate's format: 0 to 1 is the format.
 **/
struct Coverage {
    double x1 = 0.;
    double y1 = 0.;
    double x2 = 1.;
    double y2 = 1.;

    bool contains(double u,
                  double v) const
    {
        return (u >= x1) && (u < x2) && (v >= y1) && (v < y2);
    }

    bool operator==(const Coverage& other) const
    {
        return (x1 == other.x1) && (y1 == other.y1) && (x2 == other.x2) && (y2 == other.y2);
    }

    bool operator!=(const Coverage& other) const
    {
        return !(*this == other);
    }

    // This and other, enclosed.
    void unite(const Coverage& other);
};

/**
 * @brief The coverage of a projection whose plate texture lies at st * plateScale +
 * plateTranslation, st being 0 to 1 over the format, as a shader's plateTransform holds it: the
 * format when @p crop, else the whole texture, the plate's data window. The format when the
 * transform is not usable.
 **/
Coverage makeCoverage(bool crop,
                      const double plateScale[2],
                      const double plateTranslation[2]);

struct Request {
    LensModels::Model model = LensModels::Model();
    // The plate's format in full-resolution pixels and its pixel aspect ratio.
    LensModels::Frame frame = LensModels::Frame();
    LiveTextureWindow window;
    // Set for a lens that has maps and no model: the texels are its undistort map, as
    // SceneLensMaps loads it, and window is that map's, whose format is the lens's, with a texel
    // around it when it has positions at its edge. A texel of alpha 0 keeps its red and green.
    bool fromMaps = false;
    SceneLensMaps::Request maps;
    // With fromMaps, what the loaded texels depend on (the files' stamps included), and the
    // region the lens's format spans, normalised over the plate's.
    U64 mapsHash = 0;
    double regionX = 0.;
    double regionY = 0.;
    double regionWidth = 1.;
    double regionHeight = 1.;
    Coverage coverage;

    // The map's texture coordinates are st * scale + translation, st being 0 to 1 over the plate.
    void getUvTransform(double scale[2],
                        double translation[2]) const;
};

/**
 * @brief The request for model over the plate's format, covering @p coverage: the window is the
 * covered region grown to the model's undistorted bounds of it, those of the format at least.
 * Where the lens has no undistorted position along the covered region's border beyond the
 * format, the window holds that region as it is. False, with *error set, when the model is not
 * valid or the format's bounds are not finite, or the window does not fit in pixel coordinates.
 **/
bool makeRequest(const LensModels::Model& model,
                 const RectI& format,
                 double pixelAspectRatio,
                 const Coverage& coverage,
                 Request* request,
                 std::string* error) WARN_UNUSED_RETURN;

// makeRequest() covering the format.
bool makeRequest(const LensModels::Model& model,
                 const RectI& format,
                 double pixelAspectRatio,
                 Request* request,
                 std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief The request for the undistort map of @p maps, loaded on the calling thread, which must
 * not be the main thread. @p aperture is the region the
 * camera's full aperture spans, in pixels like @p plate; the map's format is fitted to it by
 * SceneLensMaps::getFormatFrame(). The request covers the format until its coverage is set,
 * which changes only its alpha. Fails with *error set when the map cannot be loaded;
 * eStatusAborted when @p aborted returned true.
 **/
SceneLensMaps::Status makeMapRequest(const SceneLensMaps::Request& maps,
                                     const LensModels::Frame& aperture,
                                     const LensModels::Frame& plate,
                                     const std::function<bool()>& aborted,
                                     Request* request,
                                     std::string* error) WARN_UNUSED_RETURN;

enum MapLookup {
    eMapLookupLoaded = 0,
    // *error holds why the map could not be loaded.
    eMapLookupFailed,
    // No thread has loaded the map yet: loadMaps() does.
    eMapLookupNotLoaded
};

/**
 * @brief makeMapRequest() from what an earlier load of the same maps found, on any thread: it
 * never loads nor waits for a load. A failure holds until forgetFailures(), the map changes or a
 * makeMapRequest() succeeds; past getFailureLifetime() it counts as not loaded, so that a scene
 * evaluated again tries the map again.
 **/
MapLookup findMapRequest(const SceneLensMaps::Request& maps,
                         const LensModels::Frame& aperture,
                         const LensModels::Frame& plate,
                         Request* request,
                         std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief Loads the maps on the calling thread, which must not be the main thread, for
 * findMapRequest() to answer; it also answers with the failures. False when @p aborted returned
 * true first.
 **/
bool loadMaps(const std::vector<SceneLensMaps::Request>& maps,
              const std::function<bool()>& aborted) WARN_UNUSED_RETURN;

/**
 * @brief loadMaps(), the maps of the frames nearest @p frame last: SceneLensMaps then still holds
 * those for the bake at @p frame, when all of them are more than it keeps. Also false when
 * @p interrupted, asked between two maps, returned true: at least one map is loaded by then, so a
 * caller interrupted over and over still gets through them all.
 **/
bool loadMapsNearestLast(std::vector<SceneLensMaps::Request> maps,
                         double frame,
                         const std::function<bool()>& aborted,
                         const std::function<bool()>& interrupted);

/**
 * @brief Has every map whose load failed tried again when next looked up, as after a Reload: it may
 * have failed for a reason the file's stamp does not show. Any thread.
 **/
void forgetFailures();

// How many forgetFailures() calls forgot one: a scene resolved with failures under an earlier count
// is to be resolved again.
U64 getForgottenFailures();

std::chrono::milliseconds getFailureLifetime();
void setFailureLifetimeForTesting(std::chrono::milliseconds lifetime);

// A digest of everything the map's texels depend on.
U64 getHash(const Request& request);

// The URI the map is served under, the same for every request with the same hash.
std::string getUri(const Request& request);

/**
 * @brief Bakes the map on the calling thread, which must not be the main thread. aborted is
 * called on the calling thread only, between bands of texels;
 * once it returns true the bake stops and returns null with *error empty. Null with *error set
 * when the map does not fit in memory.
 **/
LiveTextureBufferConstPtr bake(const Request& request,
                               const std::function<bool()>& aborted,
                               std::string* error);

/**
 * @brief Where the undistort map @p map puts the point (*u, *v) of the lens's undistorted frame on
 * its distorted one, both 0 to 1 over the map's format, read as the projection shaders read a
 * baked map: bilinear, the outside of the lens being where the filtered alpha is 0.5 or less.
 * False, leaving both, outside.
 **/
bool sampleMap(const SceneLensMaps::Map& map,
               double* u,
               double* v);

/**
 * @brief The lens-map live texture of requests, request i authored from frames[i] on, frames
 * ascending; with frames empty, the one request is authored at every frame.
 **/
LiveTextureSource makeSource(const std::vector<double>& frames,
                             const std::vector<Request>& requests);
} // namespace SceneLensMapBake

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneLensMapBake_h
