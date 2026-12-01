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

#ifndef Engine_Geo_GeoCaptureCache_h
#define Engine_Geo_GeoCaptureCache_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/** @brief Metaball kernels: how a capture region's influence falls from 1 at its centre to 0 at its radius. */
enum GeoCaptureKernelEnum {
    // 1 - 4/9 t^6 + 17/9 t^4 - 22/9 t^2.
    eGeoCaptureKernelWyvill = 0,
    // (1 - t^2)^2.
    eGeoCaptureKernelElendt,
    // A Gaussian, shifted and scaled to fall from 1 to 0 over the radius.
    eGeoCaptureKernelBlinn,
    // 1 - 3 t^2 below t = 1/3, 1.5 (1 - t)^2 above.
    eGeoCaptureKernelLinks,
    // 1 - 3 t^2 + 3 t^4 - t^6.
    eGeoCaptureKernelRenderMan,
    // 1 - 6 t^5 + 15 t^4 - 10 t^3.
    eGeoCaptureKernelHart,
};

/** @brief The kernel's weight at @p t, the distance over the radius; 0 from t = 1 on. */
double geoCaptureKernel(GeoCaptureKernelEnum kernel,
                        double t);

/**
 * @brief What a capture depends on: the geometry being deformed (its positions and the points
 * selected), the rest input, and the capture settings. The deformed input is never part of it.
 **/
struct GeoCaptureKey {
    U64 geometry = 0;
    U64 rest = 0;
    U64 params = 0;

    bool operator==(const GeoCaptureKey& other) const = default;
};

/**
 * @brief Capture weights of the geometry's points against the rest input's points, by point
 * number. The entries of the point at storage offset o are [starts[o], starts[o + 1]) of
 * restPoints and weights; points that were not captured have none. frameStarts and
 * frameNeighbours hold, the same way and indexed by rest point number, the rest points whose
 * motion gives each rest point its local frame; they are empty when the deformer has no frames.
 **/
struct GeoCapture {
    std::vector<std::size_t> starts;
    std::vector<GeoIndex> restPoints;
    std::vector<double> weights;
    std::vector<std::size_t> frameStarts;
    std::vector<GeoIndex> frameNeighbours;
};

typedef std::shared_ptr<const GeoCapture> GeoCaptureConstPtr;

/**
 * @brief The captures a deformer node computed, keyed by GeoCaptureKey and evicted least
 * recently used first once more than maxEntries are held. Thread-safe.
 **/
class GeoCaptureCache {
public:
    static constexpr std::size_t kDefaultMaxEntries = 4;

    typedef std::function<GeoCaptureConstPtr(std::string* errorMessage)> CaptureFunc;

    explicit GeoCaptureCache(std::size_t maxEntries = kDefaultMaxEntries);

    GeoCaptureCache(const GeoCaptureCache&) = delete;
    GeoCaptureCache& operator=(const GeoCaptureCache&) = delete;

    /**
     * @brief The capture held for @p key, or the one @p capture computes, which is then held.
     * Returns nullptr, with *errorMessage set by @p capture, when it fails; failures are not held.
     * Concurrent calls for one key run @p capture once: the others wait for it and share its outcome.
     **/
    GeoCaptureConstPtr findOrCapture(const GeoCaptureKey& key,
                                     const CaptureFunc& capture,
                                     std::string* errorMessage);

    /** @brief How many times findOrCapture() ran its capture function. */
    std::uint64_t captureCount() const;

    std::size_t size() const;

    void clear();

    static U64 combine(U64 seed,
                       U64 value);

    static U64 combineDouble(U64 seed,
                             double value);

    /** @brief The positions, point numbering and topology of @p detail, and the points @p mask selects. */
    static U64 geometryKey(const GeoDetail& detail,
                           const GeoElementMask& mask);

private:
    typedef std::pair<GeoCaptureKey, GeoCaptureConstPtr> Entry;

    struct InFlight {
        GeoCaptureKey key;
        bool done = false;
        GeoCaptureConstPtr result;
        std::string errorMessage;
    };

    mutable std::mutex _mutex;
    std::condition_variable _captureDone;
    std::list<std::shared_ptr<InFlight>> _inFlight;
    std::size_t _maxEntries;
    // Most recently used first.
    std::list<Entry> _entries;
    std::uint64_t _captureCount = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoCaptureCache_h
