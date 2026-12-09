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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "OverlayDrawListMap.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include <QThreadPool>

#include "Engine/OverlayDrawProbe.h"
#include "Engine/PoolParallelFor.h"

NATRON_NAMESPACE_ENTER

namespace OverlayDrawListMap {
namespace {
    typedef OverlayDrawList::Point ListPoint;
    typedef OverlayDrawList::Primitive Primitive;

    U64
    mixHash(U64 h,
            U64 v)
    {
        h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);

        return h;
    }

    U64
    mixHash(U64 h,
            double v)
    {
        U64 bits = 0;

        std::memcpy(&bits, &v, sizeof(bits));

        return mixHash(h, bits);
    }

    Point
    toMapPoint(const ListPoint& p)
    {
        Point q;

        q.x = p.x;
        q.y = p.y;

        return q;
    }

    ListPoint
    toListPoint(const Point& p)
    {
        ListPoint q;

        q.x = p.x;
        q.y = p.y;

        return q;
    }

    bool
    isFinite(const Point& p)
    {
        return std::isfinite(p.x) && std::isfinite(p.y);
    }

    std::vector<Point>
    primitivePoints(const OverlayDrawList& list,
                    const Primitive& primitive)
    {
        std::vector<Point> points;
        const std::vector<ListPoint>& all = list.points();

        points.reserve(primitive.count);
        for (std::size_t i = 0; i < primitive.count; ++i) {
            points.push_back(toMapPoint(all[primitive.first + i]));
        }

        return points;
    }

    void
    appendRuns(const std::vector<std::vector<Point>>& runs,
               std::size_t segment,
               MappedGeometry* geometry,
               std::vector<std::size_t>* runSegments)
    {
        for (const std::vector<Point>& run : runs) {
            if (run.size() < 2) {
                continue;
            }
            std::vector<ListPoint> out;
            out.reserve(run.size());
            for (const Point& p : run) {
                out.push_back(toListPoint(p));
            }
            geometry->runs.push_back(out);
            runSegments->push_back(segment);
        }
    }

    // Maps each vertex on its own, breaking the run at a vertex that does not map.
    void
    mapVertices(const OverlayPointMap::PreparedOverlayMapChain& chain,
                const std::vector<Point>& points,
                bool breakRuns,
                MappedGeometry* geometry,
                bool* pending)
    {
        std::vector<Point> seeds;
        std::vector<Point> trial;
        std::vector<ListPoint> run;

        for (std::size_t i = 0; i < points.size(); ++i) {
            Point out = points[i];
            trial = seeds;
            const OverlayPointMap::Result result = chain.mapPoint(points[i], &out, &trial, pending);
            if (OverlayPointMap::isUsable(result) && isFinite(out)) {
                seeds.swap(trial);
                run.push_back(toListPoint(out));
                geometry->sourceIndices.push_back(i);
            } else if (breakRuns && !run.empty()) {
                geometry->runs.push_back(run);
                run.clear();
            }
        }
        if (!run.empty()) {
            geometry->runs.push_back(run);
        }
    }

    OverlayDrawList::ArrowEnum
    arrowFor(OverlayDrawList::ArrowEnum arrow,
             bool keepStart,
             bool keepEnd)
    {
        const bool start = keepStart && ((arrow == OverlayDrawList::eArrowStart) || (arrow == OverlayDrawList::eArrowBoth));
        const bool end = keepEnd && ((arrow == OverlayDrawList::eArrowEnd) || (arrow == OverlayDrawList::eArrowBoth));

        if (start && end) {
            return OverlayDrawList::eArrowBoth;
        }
        if (start) {
            return OverlayDrawList::eArrowStart;
        }
        if (end) {
            return OverlayDrawList::eArrowEnd;
        }

        return OverlayDrawList::eArrowNone;
    }

    // Stands for the zoom in the key of a primitive whose mapping does not depend on it.
    const int kAnyZoom = std::numeric_limits<int>::min();

    // Everything appendMapped copies from primitive but its mapped points: colour, width, handle,
    // text, dashes, arrowheads, glyphs and the like. With geometryHash it identifies the copy.
    U64
    appearanceHash(const OverlayDrawList& list,
                   const Primitive& p)
    {
        U64 h = mixHash((U64)0, (double)p.color.r);

        h = mixHash(h, (double)p.color.g);
        h = mixHash(h, (double)p.color.b);
        h = mixHash(h, (double)p.color.a);
        h = mixHash(h, (U64)(p.color.nodeColor ? 1 : 0));
        h = mixHash(h, (double)p.width);
        h = mixHash(h, (U64)p.glyphCount);
        h = mixHash(h, (U64)(p.handleId + 1));
        h = mixHash(h, (U64)p.handleShape);
        h = mixHash(h, (U64)std::hash<std::string>()(p.text));
        h = mixHash(h, p.textOffsetX);
        h = mixHash(h, p.textOffsetY);
        h = mixHash(h, p.dashOn);
        h = mixHash(h, p.dashOff);
        h = mixHash(h, (U64)p.arrow);
        h = mixHash(h, (U64)(p.arrowFilled ? 1 : 0));
        h = mixHash(h, p.arrowLength);
        h = mixHash(h, p.arrowWidth);
        h = mixHash(h, (U64)p.anchoredShape);
        h = mixHash(h, (U64)p.glyphMode);
        h = mixHash(h, p.sizeX);
        h = mixHash(h, p.sizeY);
        h = mixHash(h, p.arcStart);
        h = mixHash(h, p.arcSpan);
        h = mixHash(h, (U64)(p.layer + 1));
        h = mixHash(h, (U64)((p.shadow ? 1 : 0) | (p.smooth ? 2 : 0)));
        const std::vector<ListPoint>& glyphs = list.glyphPoints();
        for (std::size_t i = 0; i < p.glyphCount; ++i) {
            h = mixHash(h, glyphs[p.glyphFirst + i].x);
            h = mixHash(h, glyphs[p.glyphFirst + i].y);
        }

        return h;
    }
} // anon namespace

U64
geometryHash(const OverlayDrawList& list,
             const Primitive& primitive)
{
    U64 h = mixHash((U64)0, (U64)primitive.type);

    h = mixHash(h, (U64)(primitive.closed ? 1 : 0));
    h = mixHash(h, (U64)(primitive.deformable ? 1 : 0));
    h = mixHash(h, (U64)primitive.count);
    const std::vector<ListPoint>& points = list.points();
    for (std::size_t i = 0; i < primitive.count; ++i) {
        h = mixHash(h, points[primitive.first + i].x);
        h = mixHash(h, points[primitive.first + i].y);
    }
    if (primitive.type == OverlayDrawList::ePrimitiveTypeAnchoredShape) {
        h = mixHash(h, primitive.directionX);
        h = mixHash(h, primitive.directionY);
    }

    return h;
}

bool
dependsOnZoom(const Primitive& primitive)
{
    switch (primitive.type) {
    case OverlayDrawList::ePrimitiveTypeLines:
    case OverlayDrawList::ePrimitiveTypePolyline:
    case OverlayDrawList::ePrimitiveTypePolygon:
    case OverlayDrawList::ePrimitiveTypeStroke:

        return primitive.deformable;
    case OverlayDrawList::ePrimitiveTypeAnchoredShape:

        return (primitive.directionX != 0.) || (primitive.directionY != 0.);
    default:

        return false;
    }
}

MappedGeometryConstPtr
mapGeometry(const OverlayPointMap::PreparedOverlayMapChain& chain,
            const OverlayDrawList& list,
            const Primitive& primitive,
            double tolerancePx,
            double pixelsPerUnit)
{
    std::shared_ptr<MappedGeometry> geometry = std::make_shared<MappedGeometry>();
    const std::vector<Point> points = primitivePoints(list, primitive);
    bool pending = false;
    std::vector<std::size_t> runSegments;

    switch (primitive.type) {
    case OverlayDrawList::ePrimitiveTypePoints:
    case OverlayDrawList::ePrimitiveTypeHandle:
    case OverlayDrawList::ePrimitiveTypeText:
        mapVertices(chain, points, false, geometry.get(), &pending);
        break;
    case OverlayDrawList::ePrimitiveTypeAnchoredShape: {
        mapVertices(chain, points, false, geometry.get(), &pending);
        geometry->directionX = primitive.directionX;
        geometry->directionY = primitive.directionY;
        const double length = std::hypot(primitive.directionX, primitive.directionY);
        if (geometry->runs.empty() || points.empty() || !(length > 0.) || !(pixelsPerUnit > 0.)) {
            break;
        }
        // The anchor's image of a step of one screen pixel along the direction, centred where both
        // sides map.
        const double step = 1. / pixelsPerUnit;
        const Point anchor = points[0];
        const Point centre = toMapPoint(geometry->runs[0][0]);
        Point lo = anchor, hi = anchor;
        lo.x -= step * primitive.directionX / length;
        lo.y -= step * primitive.directionY / length;
        hi.x += step * primitive.directionX / length;
        hi.y += step * primitive.directionY / length;
        Point anchorOut = anchor;
        std::vector<Point> loSeeds;
        chain.mapPoint(anchor, &anchorOut, &loSeeds, &pending);
        std::vector<Point> hiSeeds = loSeeds;
        Point loOut = lo, hiOut = hi;
        const bool loOk = OverlayPointMap::isUsable(chain.mapPoint(lo, &loOut, &loSeeds, &pending)) && isFinite(loOut);
        const bool hiOk = OverlayPointMap::isUsable(chain.mapPoint(hi, &hiOut, &hiSeeds, &pending)) && isFinite(hiOut);
        Point d;
        d.x = d.y = 0.;
        if (loOk && hiOk) {
            d.x = hiOut.x - loOut.x;
            d.y = hiOut.y - loOut.y;
        } else if (hiOk) {
            d.x = hiOut.x - centre.x;
            d.y = hiOut.y - centre.y;
        } else if (loOk) {
            d.x = centre.x - loOut.x;
            d.y = centre.y - loOut.y;
        }
        if ((d.x != 0.) || (d.y != 0.)) {
            geometry->directionX = d.x;
            geometry->directionY = d.y;
        }
        break;
    }
    case OverlayDrawList::ePrimitiveTypeLines:
        if (primitive.deformable) {
            for (std::size_t s = 0; s + 1 < points.size(); s += 2) {
                std::vector<Point> segment(points.begin() + s, points.begin() + s + 2);
                std::vector<std::vector<Point>> runs;
                chain.mapPolyline(segment, false, tolerancePx, pixelsPerUnit, &runs, &pending);
                appendRuns(runs, s / 2, geometry.get(), &runSegments);
            }
        } else {
            // Each segment stays a straight segment between its mapped ends, kept whole or dropped.
            std::vector<ListPoint> run;
            std::vector<Point> seeds;
            for (std::size_t s = 0; s + 1 < points.size(); s += 2) {
                Point a = points[s], b = points[s + 1];
                std::vector<Point> trial = seeds;
                if (!OverlayPointMap::isUsable(chain.mapPoint(points[s], &a, &trial, &pending)) || !isFinite(a)) {
                    continue;
                }
                if (!OverlayPointMap::isUsable(chain.mapPoint(points[s + 1], &b, &trial, &pending)) || !isFinite(b)) {
                    continue;
                }
                seeds.swap(trial);
                run.push_back(toListPoint(a));
                run.push_back(toListPoint(b));
            }
            if (!run.empty()) {
                geometry->runs.push_back(run);
            }
        }
        break;
    case OverlayDrawList::ePrimitiveTypePolyline:
    case OverlayDrawList::ePrimitiveTypeStroke:
    case OverlayDrawList::ePrimitiveTypePolygon: {
        const bool closed = primitive.closed || (primitive.type == OverlayDrawList::ePrimitiveTypePolygon);
        if (primitive.deformable) {
            std::vector<std::vector<Point>> runs;
            chain.mapPolyline(points, closed, tolerancePx, pixelsPerUnit, &runs, &pending);
            appendRuns(runs, 0, geometry.get(), &runSegments);
            // A closed curve that mapped whole comes back as one run ending on its first point; the
            // primitive closes it again.
            if (closed && (geometry->runs.size() == 1) && (geometry->runs[0].size() > 2)) {
                const ListPoint& head = geometry->runs[0].front();
                const ListPoint& tail = geometry->runs[0].back();
                if ((head.x == tail.x) && (head.y == tail.y)) {
                    geometry->runs[0].pop_back();
                    geometry->closed = true;
                }
            }
        } else {
            mapVertices(chain, points, true, geometry.get(), &pending);
            geometry->closed = closed && (geometry->runs.size() == 1) && (geometry->sourceIndices.size() == points.size());
            runSegments.assign(geometry->runs.size(), 0);
        }
        break;
    }
    } // switch

    for (std::size_t r = 0; r < runSegments.size(); ++r) {
        const bool first = (r == 0) || (runSegments[r - 1] != runSegments[r]);
        const bool last = (r + 1 == runSegments.size()) || (runSegments[r + 1] != runSegments[r]);
        geometry->runEnds.push_back((unsigned char)((first ? 1 : 0) | (last ? 2 : 0)));
    }
    geometry->pending = pending;

    return geometry;
} // mapGeometry

std::size_t
appendMapped(const OverlayDrawList& list,
             const Primitive& primitive,
             const MappedGeometry& geometry,
             OverlayDrawList* out)
{
    if (geometry.runs.empty()) {
        return 0;
    }
    const std::vector<ListPoint> noGlyphs;
    std::vector<ListPoint> glyphs;
    if (primitive.glyphCount) {
        const std::vector<ListPoint>& allGlyphs = list.glyphPoints();
        glyphs.assign(allGlyphs.begin() + primitive.glyphFirst, allGlyphs.begin() + primitive.glyphFirst + primitive.glyphCount);
    }
    std::size_t added = 0;

    switch (primitive.type) {
    case OverlayDrawList::ePrimitiveTypePoints:
        out->addCopy(primitive, geometry.runs[0], noGlyphs);

        return 1;
    case OverlayDrawList::ePrimitiveTypeHandle:
    case OverlayDrawList::ePrimitiveTypeText:
        if (geometry.runs[0].size() != primitive.count) {
            return 0;
        }
        out->addCopy(primitive, geometry.runs[0], glyphs);

        return 1;
    case OverlayDrawList::ePrimitiveTypeAnchoredShape: {
        Primitive copy = primitive;
        copy.directionX = geometry.directionX;
        copy.directionY = geometry.directionY;
        out->addCopy(copy, geometry.runs[0], glyphs);

        return 1;
    }
    case OverlayDrawList::ePrimitiveTypeLines:
        if (!primitive.deformable) {
            out->addCopy(primitive, geometry.runs[0], noGlyphs);

            return 1;
        }
        break;
    case OverlayDrawList::ePrimitiveTypePolygon:
        if ((geometry.runs.size() != 1) || !geometry.closed || (geometry.runs[0].size() < 3)) {
            return 0;
        }
        out->addCopy(primitive, geometry.runs[0], noGlyphs);

        return 1;
    default:
        break;
    }

    for (std::size_t r = 0; r < geometry.runs.size(); ++r) {
        if (geometry.runs[r].size() < 2) {
            continue;
        }
        const unsigned ends = (r < geometry.runEnds.size()) ? geometry.runEnds[r] : 3u;
        Primitive copy = primitive;
        if (copy.type == OverlayDrawList::ePrimitiveTypeLines) {
            copy.type = OverlayDrawList::ePrimitiveTypePolyline;
        }
        copy.closed = geometry.closed;
        copy.arrow = arrowFor(primitive.arrow, (ends & 1) != 0, (ends & 2) != 0);
        out->addCopy(copy, geometry.runs[r], noGlyphs);
        ++added;
    }

    return added;
} // appendMapped

void
mapList(const OverlayPointMap::PreparedOverlayMapChain& chain,
        const OverlayDrawList& list,
        double tolerancePx,
        double pixelsPerUnit,
        OverlayDrawList* out,
        bool* pending)
{
    out->clear();
    for (const Primitive& primitive : list.primitives()) {
        MappedGeometryConstPtr geometry = mapGeometry(chain, list, primitive, tolerancePx, pixelsPerUnit);
        if (pending && geometry->pending) {
            *pending = true;
        }
        appendMapped(list, primitive, *geometry, out);
    }
}

namespace {
    // Jobs started from the thread calling update() are handed to the pool from a pool thread, in
    // one batch: hundreds of mappers starting a job each in one pass would otherwise cost that
    // thread more than the pass's whole overlay budget.
    struct JobQueue {
        std::mutex mutex;
        std::vector<std::function<void()>> jobs;
        bool draining = false;
    };

    JobQueue&
    jobQueue()
    {
        static JobQueue queue;

        return queue;
    }

    void
    startOnPool(std::function<void()>&& job)
    {
        JobQueue& queue = jobQueue();
        {
            std::lock_guard<std::mutex> lock(queue.mutex);
            queue.jobs.push_back(std::move(job));
            if (queue.draining) {
                return;
            }
            queue.draining = true;
        }
        PoolQueueWait::startOnGlobalPool(PoolQueueWait::eClassOverlay, []() {
            JobQueue& q = jobQueue();
            for (;;) {
                std::vector<std::function<void()>> batch;
                {
                    std::lock_guard<std::mutex> lock(q.mutex);
                    if (q.jobs.empty()) {
                        q.draining = false;

                        return;
                    }
                    batch.swap(q.jobs);
                }
                for (std::function<void()>& j : batch) {
                    PoolQueueWait::startOnGlobalPool(PoolQueueWait::eClassOverlay, std::move(j));
                }
            }
        });
    }

    // What update() replaces is freed on a pool thread: a landing remap replaces every mapper's
    // copy in one pass, and freeing them all there cost that pass several times its budget.
    struct RetireQueue {
        std::mutex mutex;
        std::vector<std::shared_ptr<const void>> items;
        bool draining = false;
    };

    RetireQueue&
    retireQueue()
    {
        static RetireQueue queue;

        return queue;
    }

    void
    retire(std::shared_ptr<const void>&& item)
    {
        if (!item) {
            return;
        }
        RetireQueue& queue = retireQueue();
        {
            std::lock_guard<std::mutex> lock(queue.mutex);
            queue.items.push_back(std::move(item));
            if (queue.draining) {
                return;
            }
            queue.draining = true;
        }
        PoolQueueWait::startOnGlobalPool(PoolQueueWait::eClassOverlay, []() {
            RetireQueue& q = retireQueue();
            for (;;) {
                std::vector<std::shared_ptr<const void>> batch;
                {
                    std::lock_guard<std::mutex> lock(q.mutex);
                    if (q.items.empty()) {
                        q.draining = false;

                        return;
                    }
                    batch.swap(q.items);
                }
            }
        });
    }

    void
    assemble(const OverlayDrawList& source,
             const std::vector<MappedGeometryConstPtr>& used,
             OverlayDrawList* out,
             std::vector<std::pair<ListPoint, ListPoint>>* anchors)
    {
        out->clear();
        anchors->clear();
        const std::vector<Primitive>& primitives = source.primitives();
        const std::vector<ListPoint>& points = source.points();
        for (std::size_t i = 0; (i < primitives.size()) && (i < used.size()); ++i) {
            if (!used[i]) {
                continue;
            }
            const Primitive& p = primitives[i];
            const MappedGeometry& g = *used[i];
            if (!appendMapped(source, p, g, out) || g.runs.empty()) {
                continue;
            }
            const bool anchored = (p.type == OverlayDrawList::ePrimitiveTypePoints) || (p.type == OverlayDrawList::ePrimitiveTypeHandle) || (p.type == OverlayDrawList::ePrimitiveTypeAnchoredShape);
            if (!anchored) {
                continue;
            }
            for (std::size_t j = 0; (j < g.runs[0].size()) && (j < g.sourceIndices.size()); ++j) {
                // A fallback mapped from an earlier version of this primitive may have more points.
                if (g.sourceIndices[j] < p.count) {
                    anchors->push_back(std::make_pair(g.runs[0][j], points[p.first + g.sourceIndices[j]]));
                }
            }
        }
    }
} // anon namespace

struct Mapper::State {
    struct Entry {
        Key key;
        MappedGeometryConstPtr geometry;
        unsigned long long generation = 0;
        // Made through a leg that was not settled, so made again once its map arrives.
        bool provisional = false;
        bool inFlight = false;
        Key inFlightKey;
        unsigned long long inFlightJob = 0;
    };

    // A copy a job assembled once every primitive of its build had its mapping for its key.
    struct Published {
        unsigned long long serial = 0;
        unsigned long long buildId = 0;
        Key key;
        unsigned long long generation = 0;
        // The copy update() shows is already made of these mappings, so none was assembled.
        bool same = false;
        bool pending = false;
        OverlayDrawList list;
        AnchorList anchors;
        UsedListConstPtr used;
        std::vector<OverlayDrawList::PrimitiveTypeEnum> types;
    };

    std::mutex mutex;
    std::unordered_map<U64, Entry> entries;
    unsigned long long generation = 0;
    unsigned long long nextJob = 1;
    int running = 0;
    std::condition_variable idle;
    std::atomic<unsigned long long> epoch { 0 };
    std::atomic<unsigned long long> mappings { 0 };
    // Moves whenever a result lands or is dropped, a copy is published and pending legs are
    // invalidated: the only things besides the source and the key that change what update() would do.
    std::atomic<unsigned long long> changes { 0 };
    unsigned long long publishSerial = 0;
    std::unique_ptr<Published> published;
    // What the copy update() shows was made of.
    UsedListConstPtr shown;
    std::mutex callbackMutex;
    std::function<void()> callback;

    // Under mutex.
    bool exact(const Entry& entry,
               const Key& key) const
    {
        const bool unsettled = entry.geometry && (entry.geometry->pending || entry.provisional);

        return entry.geometry && (entry.key == key) && (!unsettled || (entry.generation == generation));
    }

    void notifyLanded()
    {
        std::lock_guard<std::mutex> lock(callbackMutex);
        if (callback) {
            callback();
        }
    }
};

struct Mapper::Job : public std::enable_shared_from_this<Mapper::Job> {
    std::shared_ptr<State> state;
    std::shared_ptr<const OverlayDrawList> work;
    std::shared_ptr<const std::vector<U64>> hashes;
    std::shared_ptr<const std::vector<bool>> zoomDependent;
    Request request;
    Key key;
    unsigned long long epoch = 0;
    // Claimed by update(); a resolving job claims what is missing itself.
    std::vector<std::size_t> todo;
    bool resolve = false;
    unsigned long long id = 0;
    unsigned long long generation = 0;
    // A job whose chain another job is preparing ends its run there and is run again with it.
    bool started = false;
    bool havePrepared = false;
    OverlayPointMap::PreparedOverlayMapChainConstPtr prepared;
    bool probing = false;
    OverlayDrawProbe::JobRecord record;

    const Key& keyOf(std::size_t i,
                     const Key& anyZoom) const
    {
        return (*zoomDependent)[i] ? key : anyZoom;
    }

    void claim();
    // False when the chain is being prepared elsewhere and this job was left to run again.
    bool prepare();
    void map(bool* landed, bool* abandoned);
    bool publish(bool* raced);
    void run();
};

void
Mapper::Job::claim()
{
    Key anyZoom = key;

    anyZoom.zoom = kAnyZoom;
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->epoch.load() != epoch) {
        return;
    }
    generation = state->generation;
    for (std::size_t i = 0; i < hashes->size(); ++i) {
        const Key& k = keyOf(i, anyZoom);
        State::Entry& entry = state->entries[(*hashes)[i]];
        // A job from an older generation still lands, and lands provisional if its legs were
        // unsettled, so it is never replaced: a slow prepare would otherwise be restarted by every
        // overlayMapChanged and its result dropped, and the mapping would never land.
        if (state->exact(entry, k) || (entry.inFlight && (entry.inFlightKey == k))) {
            continue;
        }
        if (!id) {
            id = state->nextJob++;
        }
        entry.inFlight = true;
        entry.inFlightKey = k;
        entry.inFlightJob = id;
        todo.push_back(i);
    }
}

bool
Mapper::Job::prepare()
{
    if (havePrepared) {
        return true;
    }
    if (state->epoch.load() != epoch) {
        havePrepared = true;

        return true;
    }
    std::shared_ptr<Job> self = shared_from_this();
    const OverlayPointMap::OverlayMapChain::PreparedFn then = [self](const OverlayPointMap::PreparedOverlayMapChainConstPtr& ready,
                                                                     bool retry) {
        if (!retry) {
            self->prepared = ready;
            self->havePrepared = true;
            self->record.prepare.chainCached = true;
        }
        startOnPool([self]() { self->run(); });
    };
    bool deferred = false;
    OverlayPointMap::PreparedOverlayMapChainConstPtr ready = request.chain.prepareOrDefer(request.time, request.view, probing ? &record.prepare : 0, then, &deferred);
    if (deferred) {
        // then may already be running this job on another thread: touch nothing more.
        return false;
    }
    prepared = ready;
    havePrepared = true;

    return true;
}

void
Mapper::Job::map(bool* landed,
                 bool* abandoned)
{
    Key anyZoom = key;
    anyZoom.zoom = kAnyZoom;
    const std::size_t count = todo.size();
    std::vector<MappedGeometryConstPtr> results(count);
    std::atomic<unsigned long long> evals(0);
    double mapStartMs = 0.;
    if (probing) {
        mapStartMs = OverlayDrawProbe::nowMs();
        record.prepareMs = mapStartMs - record.startMs;
    }
    // A leg still waiting on its image moves no point yet; its results are drawn but are made again
    // once the node says its map arrived.
    const bool settled = !prepared || prepared->settled();
    if (prepared) {
        parallelForOnGlobalPool((int)count, QThreadPool::globalInstance()->maxThreadCount(), [&](int i) {
            if (state->epoch.load() != epoch) {
                return;
            }
            const unsigned long long before = OverlayPointMap::threadEvaluations();
            results[i] = mapGeometry(*prepared, *work, work->primitives()[todo[i]], request.tolerancePx, request.pixelsPerUnit);
            evals.fetch_add(OverlayPointMap::threadEvaluations() - before);
            state->mappings.fetch_add(1);
        });
    }
    if (probing && prepared) {
        record.mapMs = OverlayDrawProbe::nowMs() - mapStartMs;
        record.evals = evals.load();
    }
    if (!prepared) {
        // The chain cannot be prepared, as when one of its nodes is gone: nothing is drawn, and
        // nothing is mapped again until the key moves.
        static const MappedGeometryConstPtr nothing = std::make_shared<const MappedGeometry>();
        std::fill(results.begin(), results.end(), nothing);
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        const bool current = (state->epoch.load() == epoch);
        for (std::size_t i = 0; i < count; ++i) {
            std::unordered_map<U64, State::Entry>::iterator it = state->entries.find((*hashes)[todo[i]]);
            if ((it == state->entries.end()) || !it->second.inFlight || (it->second.inFlightJob != id)) {
                continue;
            }
            it->second.inFlight = false;
            if (current && results[i]) {
                it->second.key = keyOf(todo[i], anyZoom);
                it->second.geometry = results[i];
                it->second.generation = generation;
                it->second.provisional = !settled;
                *landed = true;
            } else if (!current) {
                *abandoned = true;
            }
        }
        state->changes.fetch_add(1);
    }
    if (probing) {
        record.endMs = OverlayDrawProbe::nowMs();
        record.settled = settled;
        record.outcome = *landed ? "landed" : (*abandoned ? "abandoned" : "dropped");
        OverlayDrawProbe::noteJob(record);
    }
    prepared.reset();
} // Mapper::Job::map

bool
Mapper::Job::publish(bool* raced)
{
    const std::size_t n = hashes->size();
    Key anyZoom = key;

    anyZoom.zoom = kAnyZoom;
    std::unique_ptr<State::Published> copy(new State::Published);
    std::shared_ptr<UsedList> used = std::make_shared<UsedList>(n);
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->epoch.load() != epoch) {
            return false;
        }
        copy->generation = state->generation;
        for (std::size_t i = 0; i < n; ++i) {
            std::unordered_map<U64, State::Entry>::const_iterator it = state->entries.find((*hashes)[i]);
            if ((it == state->entries.end()) || !state->exact(it->second, keyOf(i, anyZoom))) {
                return false;
            }
            (*used)[i] = it->second.geometry;
            copy->pending = copy->pending || it->second.geometry->pending || it->second.provisional;
        }
        copy->same = state->shown && (*state->shown == *used);
    }
    copy->buildId = work->buildId();
    copy->key = key;
    copy->used = used;
    if (!copy->same) {
        assemble(*work, *used, &copy->list, &copy->anchors);
        copy->types.reserve(n);
        for (const Primitive& p : work->primitives()) {
            copy->types.push_back(p.type);
        }
    }
    std::lock_guard<std::mutex> lock(state->mutex);
    if ((state->epoch.load() != epoch) || (copy->pending && (copy->generation != state->generation))) {
        // What made it stale may have been seen by update() while this ran, and so not asked for.
        *raced = true;
        state->changes.fetch_add(1);

        return false;
    }
    copy->serial = ++state->publishSerial;
    state->published = std::move(copy);
    state->changes.fetch_add(1);

    return true;
} // Mapper::Job::publish

void
Mapper::Job::run()
{
    if (!started) {
        started = true;
        if (resolve) {
            claim();
            if (!todo.empty()) {
                OverlayDrawProbe::noteJobStarted();
            }
        }
        probing = !todo.empty() && OverlayDrawProbe::jobsEnabled();
        if (probing) {
            record.id = id;
            record.startMs = OverlayDrawProbe::nowMs();
            record.prims = (int)todo.size();
            for (std::size_t i : todo) {
                record.points += (unsigned long long)work->primitives()[i].count;
            }
        }
    }
    if (!todo.empty() && !prepare()) {
        return;
    }
    bool landed = false;
    bool abandoned = false;
    if (!todo.empty()) {
        map(&landed, &abandoned);
    }
    bool raced = false;
    const bool published = publish(&raced);
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        --state->running;
    }
    state->idle.notify_all();
    if (landed || abandoned || published || raced) {
        state->notifyLanded();
    }
}

Mapper::Mapper()
    : _state(std::make_shared<State>())
{
}

Mapper::~Mapper()
{
    // A running job holds the state, so it finishes into it; only its callback must not outlive us.
    _state->epoch.fetch_add(1);
    std::lock_guard<std::mutex> lock(_state->callbackMutex);
    _state->callback = std::function<void()>();
}

void
Mapper::setLandedCallback(const std::function<void()>& callback)
{
    std::lock_guard<std::mutex> lock(_state->callbackMutex);
    _state->callback = callback;
}

void
Mapper::invalidatePending()
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    ++_state->generation;
    _state->changes.fetch_add(1);
}

bool
Mapper::waitForIdle(int timeoutMs) const
{
    std::unique_lock<std::mutex> lock(_state->mutex);

    return _state->idle.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] { return _state->running == 0; });
}

unsigned long long
Mapper::mappingCount() const
{
    return _state->mappings.load();
}

void
Mapper::shareBuild(const OverlayDrawList& source)
{
    // One copy per build serves every key, so a change of chain, time or zoom copies nothing.
    if (!_snapshot) {
        _snapshot = std::make_shared<const OverlayDrawList>(source);
    }
    if (!_sharedHashes) {
        _sharedHashes = std::make_shared<const std::vector<U64>>(_hashes);
        _sharedZoomDependent = std::make_shared<const std::vector<bool>>(_zoomDependent);
    }
}

void
Mapper::startResolveJob(const OverlayDrawList& source,
                        const Request& request)
{
    shareBuild(source);
    std::shared_ptr<Job> job = std::make_shared<Job>();
    job->state = _state;
    job->work = _snapshot;
    job->hashes = _sharedHashes;
    job->zoomDependent = _sharedZoomDependent;
    job->request = request;
    job->key = _lastKey;
    job->epoch = _state->epoch.load();
    job->resolve = true;
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        ++_state->running;
    }
    startOnPool([job]() { job->run(); });
}

const OverlayDrawList&
Mapper::update(const OverlayDrawList& source,
               const Request& request)
{
    const std::vector<Primitive>& primitives = source.primitives();
    const std::size_t n = primitives.size();
    const bool rebuilt = (source.buildId() != _hashedBuildId) || (_hashes.size() != n);

    if (rebuilt) {
        _hashes.resize(n);
        _zoomDependent.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            _hashes[i] = geometryHash(source, primitives[i]);
            _zoomDependent[i] = dependsOnZoom(primitives[i]);
        }
        _hashedBuildId = source.buildId();
        _contentHashes.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            _contentHashes[i] = mixHash(_hashes[i], appearanceHash(source, primitives[i]));
        }
        _snapshot.reset();
        _sharedHashes.reset();
        _sharedZoomDependent.reset();
    }

    Key key;
    key.chainHash = request.chainHash ? request.chainHash : request.chain.hash();
    key.time = request.time;
    key.view = (int)request.view;
    key.zoom = OverlayDrawList::zoomBucket((request.pixelsPerUnit > 0.) ? 1. / request.pixelsPerUnit : 1.);
    const bool keyChanged = !_hasKey || !(key == _lastKey);
    if (keyChanged) {
        // Nothing will draw what is still being mapped for the previous key.
        _state->epoch.fetch_add(1);
        _lastKey = key;
        _hasKey = true;
    }

    // The source is the one the copy was made from: what can change is the key and what the jobs
    // did, and the jobs assemble the copy, so the cost here must not grow with the list.
    if (!rebuilt && _upToDate && key.chainHash) {
        if (!keyChanged && (_state->changes.load() == _seenChanges)) {
            return _mapped;
        }
        // Invalidating pending legs changes nothing in a copy that has none.
        if (!keyChanged && _complete && !_pending) {
            _seenChanges = _state->changes.load();

            return _mapped;
        }
        bool start = keyChanged;
        std::shared_ptr<const void> retired;
        {
            std::lock_guard<std::mutex> lock(_state->mutex);
            State::Published* copy = _state->published.get();
            const bool usable = copy && (copy->buildId == _hashedBuildId) && (copy->key == key) && (!copy->pending || (copy->generation == _state->generation)) && (!copy->same || (_used && (*_used == *copy->used)));
            if (usable) {
                // The copy leaves with what it replaced, to be freed off this thread.
                if (!copy->same) {
                    std::swap(_mapped, copy->list);
                    _anchors.swap(copy->anchors);
                    _usedTypes.swap(copy->types);
                    _used.swap(copy->used);
                    _assembledContent = _contentHashes;
                    _state->shown = _used;
                    ++_taken;
                }
                _pending = copy->pending;
                _complete = true;
                retired = std::shared_ptr<State::Published>(std::move(_state->published));
                _seenChanges = _state->changes.load();
            } else {
                // A job still running publishes or reports when it ends.
                start = start || (_state->running == 0);
                _seenChanges = _state->changes.load();
            }
        }
        if (retired) {
            retire(std::move(retired));

            return _mapped;
        }
        _complete = _complete && !_pending && !keyChanged;
        if (start) {
            startResolveJob(source, request);
        }

        return _mapped;
    }

    Key anyZoom = key;
    anyZoom.zoom = kAnyZoom;

    UsedList used(n);
    std::vector<std::size_t> todo;
    bool complete = true;
    unsigned long long job = 0;
    unsigned long long generation = 0;
    unsigned long long seenChanges = 0;
    bool provisional = false;
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        generation = _state->generation;
        seenChanges = _state->changes.load();
        if (key.chainHash) {
            for (std::size_t i = 0; i < n; ++i) {
                const Key& k = _zoomDependent[i] ? key : anyZoom;
                State::Entry& entry = _state->entries[_hashes[i]];
                if (_state->exact(entry, k)) {
                    used[i] = entry.geometry;
                    provisional = provisional || entry.provisional;
                    continue;
                }
                complete = false;
                // As in Job::claim, a job in flight for the key is left to land.
                const bool requested = entry.inFlight && (entry.inFlightKey == k);
                if (!requested) {
                    if (!job) {
                        job = _state->nextJob++;
                    }
                    entry.inFlight = true;
                    entry.inFlightKey = k;
                    entry.inFlightJob = job;
                    todo.push_back(i);
                }
                if (entry.geometry) {
                    used[i] = entry.geometry;
                    provisional = provisional || entry.provisional;
                } else if (_used && (i < _used->size()) && (*_used)[i] && (i < _usedTypes.size()) && (_usedTypes[i] == primitives[i].type)) {
                    used[i] = (*_used)[i];
                }
            }
        }
        if (rebuilt) {
            const std::unordered_set<U64> live(_hashes.begin(), _hashes.end());
            for (std::unordered_map<U64, State::Entry>::iterator it = _state->entries.begin(); it != _state->entries.end();) {
                if (!it->second.inFlight && !live.count(it->first)) {
                    it = _state->entries.erase(it);
                } else {
                    ++it;
                }
            }
        }
        if (!todo.empty()) {
            ++_state->running;
        }
    }

    if (!todo.empty()) {
        // Jobs map a copy, since the source is rebuilt on this thread while they run.
        shareBuild(source);
        std::shared_ptr<Job> work = std::make_shared<Job>();
        work->state = _state;
        work->work = _snapshot;
        work->hashes = _sharedHashes;
        work->zoomDependent = _sharedZoomDependent;
        work->request = request;
        work->key = key;
        work->epoch = _state->epoch.load();
        work->todo.swap(todo);
        work->id = job;
        work->generation = generation;
        OverlayDrawProbe::noteJobStarted();
        startOnPool([work]() { work->run(); });
    }

    std::vector<OverlayDrawList::PrimitiveTypeEnum> types(n);
    bool pending = false;
    for (std::size_t i = 0; i < n; ++i) {
        types[i] = primitives[i].type;
        if (used[i] && used[i]->pending) {
            pending = true;
        }
    }
    _pending = pending || provisional;
    _complete = complete;
    _seenChanges = seenChanges;
    _upToDate = true;

    // Same primitives, drawn the same, from the same mappings: the copy stays as it is.
    if (_used && (used == *_used) && (_contentHashes == _assembledContent) && (types == _usedTypes) && !_mapped.primitives().empty()) {
        return _mapped;
    }
    ++_assemblies;
    std::shared_ptr<const void> replaced = std::move(_used);
    _used = std::make_shared<const UsedList>(std::move(used));
    assemble(source, *_used, &_mapped, &_anchors);
    _usedTypes.swap(types);
    _assembledContent = _contentHashes;
    {
        std::lock_guard<std::mutex> lock(_state->mutex);
        _state->shown = _used;
    }
    retire(std::move(replaced));

    return _mapped;
} // Mapper::update

bool
Mapper::nearestAnchor(double x,
                      double y,
                      double pixelScaleX,
                      double pixelScaleY,
                      double* radiusPx,
                      OverlayDrawList::Point* source) const
{
    if (!(pixelScaleX > 0.) || !(pixelScaleY > 0.)) {
        return false;
    }
    double best = (*radiusPx) * (*radiusPx);
    bool found = false;

    for (const std::pair<ListPoint, ListPoint>& anchor : _anchors) {
        const double dx = (anchor.first.x - x) / pixelScaleX;
        const double dy = (anchor.first.y - y) / pixelScaleY;
        const double d = dx * dx + dy * dy;
        if (d <= best) {
            best = d;
            *source = anchor.second;
            found = true;
        }
    }
    if (found) {
        *radiusPx = std::sqrt(best);
    }

    return found;
}
} // namespace OverlayDrawListMap

NATRON_NAMESPACE_EXIT
