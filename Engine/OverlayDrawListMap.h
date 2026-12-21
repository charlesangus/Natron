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

#ifndef Engine_OverlayDrawListMap_h
#define Engine_OverlayDrawListMap_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/OverlayDrawList.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/ViewIdx.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Drawing an overlay draw list through a non-linear OverlayMapChain: a copy of the list in
 * the viewed node's canonical space, drawn with an identity modelview. Deformable curves bend
 * with the image; points, handles, text and anchored shapes move with their anchor only, so they
 * keep their size on screen, and an anchored shape turns as the chain's local Jacobian turns its
 * direction. A vertex with no image is dropped and its curve breaks there.
 **/
namespace OverlayDrawListMap {
const double kDefaultTolerancePx = 4.;

/**
 * @brief One primitive's canonical geometry mapped into the viewed node's space. runs holds the
 * pieces that mapped: for points, handles, text and anchored shapes one run of the vertices that
 * mapped (sourceIndices gives each one's index within the primitive); for straight lines one run
 * of the segments whose ends both mapped; for deformable lines one run per piece of each segment's
 * curve; for polylines, strokes and polygons the pieces the outline broke into.
 **/
struct MappedGeometry {
    std::vector<std::vector<OverlayDrawList::Point>> runs;
    std::vector<std::size_t> sourceIndices;
    // For curves, per run: bit 0 when it starts its source segment, bit 1 when it ends it, so a
    // broken curve keeps its arrowheads at its own ends only.
    std::vector<unsigned char> runEnds;
    // The single run closes on itself as the source did. A deformable curve's run instead ends on
    // its first point.
    bool closed = false;
    double directionX = 0.;
    double directionY = 0.;
    // A leg was pending and moved no point.
    bool pending = false;
};

typedef std::shared_ptr<const MappedGeometry> MappedGeometryConstPtr;

/**
 * @brief Identifies everything mapGeometry reads of primitive: its type, closure, deformability,
 * points and direction. Colour, width, handle id and the like are not part of it, so they change
 * without a remap.
 **/
U64 geometryHash(const OverlayDrawList& list, const OverlayDrawList::Primitive& primitive);

/**
 * @brief Whether primitive's mapping depends on the zoom: deformable curves subdivide to a screen
 * tolerance, and an anchored shape's direction is differenced over a screen pixel.
 **/
bool dependsOnZoom(const OverlayDrawList::Primitive& primitive);

/**
 * @brief Maps primitive of list through chain. pixelsPerUnit is screen pixels per canonical unit of
 * the viewed space; deformable curves are subdivided until the mapped curve is within tolerancePx
 * of the drawn one. Pending legs move no point.
 **/
MappedGeometryConstPtr mapGeometry(const OverlayPointMap::PreparedOverlayMapChain& chain,
                                   const OverlayDrawList& list,
                                   const OverlayDrawList::Primitive& primitive,
                                   double tolerancePx,
                                   double pixelsPerUnit);

/**
 * @brief Appends what primitive of list draws as once mapped to geometry, and returns how many
 * primitives that is: none where nothing mapped, and several where a curve broke.
 **/
std::size_t appendMapped(const OverlayDrawList& list,
                         const OverlayDrawList::Primitive& primitive,
                         const MappedGeometry& geometry,
                         OverlayDrawList* out);

/**
 * @brief Replaces out with the mapped copy of list, mapping everything on the calling thread.
 * *pending, when given, is set when a leg was pending.
 **/
void mapList(const OverlayPointMap::PreparedOverlayMapChain& chain,
             const OverlayDrawList& list,
             double tolerancePx,
             double pixelsPerUnit,
             OverlayDrawList* out,
             bool* pending);

/**
 * @brief Keeps one draw list's mapped copy for a viewer. Mapping runs on the global thread pool,
 * never on the thread calling update(). Each primitive's mapping is cached by its geometry and by
 * (chain hash, time, view, zoom bucket), so a list rebuilt after one shape changed maps only that
 * shape again, and identical geometry maps once. Until a primitive's mapping lands, the copy holds
 * its last mapping under any key, or the last mapping of the primitive at the same index, or leaves
 * it out.
 *
 * Once every primitive of the list has its mapping for the current key, the job that completed it
 * assembles the copy, and update() takes it as it is. update() assembles the copy itself only when
 * the source was rebuilt, so a new key or a landing costs it the same however long the list is.
 *
 * update() and the queries are called from one thread; the mapping runs on others. A mapper may be
 * destroyed with mappings running: they finish and their results are dropped.
 **/
class Mapper {
public:
    struct Request {
        OverlayPointMap::OverlayMapChain chain;
        // chain.hash() when not 0, for a caller drawing many lists through one chain.
        U64 chainHash = 0;
        double time = 0.;
        ViewIdx view;
        // Screen pixels per canonical unit of the viewed space.
        double pixelsPerUnit = 1.;
        double tolerancePx = kDefaultTolerancePx;
    };

    Mapper();

    ~Mapper();

    Mapper(const Mapper&) = delete;
    Mapper& operator=(const Mapper&) = delete;

    /**
     * @brief Called on a pool thread whenever mappings land, or a mapping was abandoned and must be
     * asked for again; it should only post a redraw to the thread calling update().
     **/
    void setLandedCallback(const std::function<void()>& callback);

    /**
     * @brief Brings the mapped copy of source up to date as far as the finished mappings allow, starts
     * mapping whatever is missing, and returns the copy.
     **/
    const OverlayDrawList& update(const OverlayDrawList& source, const Request& request);

    const OverlayDrawList& mapped() const
    {
        return _mapped;
    }

    // The copy last returned holds geometry mapped through a pending leg.
    bool pending() const
    {
        return _pending;
    }

    // Every primitive of the copy last returned is its mapping for the current key.
    bool complete() const
    {
        return _complete;
    }

    /**
     * @brief The maps of pending legs may have arrived, as a node's overlayMapChanged says: mappings
     * made through a pending leg are made again at the next update().
     **/
    void invalidatePending();

    // Waits until no mapping runs; false after timeoutMs. For tests and benches.
    bool waitForIdle(int timeoutMs) const;

    // How many primitives have been mapped, for tests.
    unsigned long long mappingCount() const;

    // How many times update() assembled the mapped copy on the calling thread, for tests.
    unsigned long long assemblyCount() const
    {
        return _assemblies;
    }

    // How many copies assembled by a job update() took, for tests.
    unsigned long long takenCount() const
    {
        return _taken;
    }

    /**
     * @brief The source position of the point, handle or anchored-shape anchor of the copy nearest
     * (x, y) in the viewed space, within *radiusPx screen pixels, where a screen pixel is pixelScaleX
     * by pixelScaleY canonical units; *radiusPx becomes its distance, so a search over several
     * mappers keeps the nearest. False when there is none.
     **/
    bool nearestAnchor(double x,
                       double y,
                       double pixelScaleX,
                       double pixelScaleY,
                       double* radiusPx,
                       OverlayDrawList::Point* source) const;

    struct State;

private:
    struct Key {
        U64 chainHash = 0;
        double time = 0.;
        int view = 0;
        int zoom = 0;

        bool operator==(const Key& other) const
        {
            return (chainHash == other.chainHash) && (time == other.time) && (view == other.view) && (zoom == other.zoom);
        }
    };

    typedef std::vector<MappedGeometryConstPtr> UsedList;
    typedef std::shared_ptr<const UsedList> UsedListConstPtr;
    typedef std::vector<std::pair<OverlayDrawList::Point, OverlayDrawList::Point>> AnchorList;

    struct Job;

    void startResolveJob(const OverlayDrawList& source, const Request& request);

    void shareBuild(const OverlayDrawList& source);

    std::shared_ptr<State> _state;
    OverlayDrawList _mapped;
    unsigned long long _hashedBuildId = 0;
    std::vector<U64> _hashes;
    std::vector<bool> _zoomDependent;
    bool _hasKey = false;
    Key _lastKey;
    // What the copy was last assembled from: per source primitive, a hash of everything it draws
    // but its mapping, and the mapping used.
    std::vector<U64> _contentHashes;
    std::vector<U64> _assembledContent;
    // The mapper's state counter when update() last looked at the state, so that an update with
    // nothing new returns without visiting a primitive.
    unsigned long long _seenChanges = 0;
    bool _upToDate = false;
    unsigned long long _assemblies = 0;
    unsigned long long _taken = 0;
    UsedListConstPtr _used;
    std::vector<OverlayDrawList::PrimitiveTypeEnum> _usedTypes;
    // Each anchor of the copy, mapped then source.
    AnchorList _anchors;
    bool _pending = false;
    bool _complete = true;
    // The source as of its current build, which jobs map from, with its primitives' hashes.
    std::shared_ptr<const OverlayDrawList> _snapshot;
    std::shared_ptr<const std::vector<U64>> _sharedHashes;
    std::shared_ptr<const std::vector<bool>> _sharedZoomDependent;
};
} // namespace OverlayDrawListMap

NATRON_NAMESPACE_EXIT

#endif // Engine_OverlayDrawListMap_h
