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
#include <QtConcurrentRun> // QtCore on Qt4, QtConcurrent on Qt5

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

    std::mutex mutex;
    std::unordered_map<U64, Entry> entries;
    unsigned long long generation = 0;
    unsigned long long nextJob = 1;
    int running = 0;
    std::condition_variable idle;
    std::atomic<unsigned long long> epoch { 0 };
    std::atomic<unsigned long long> mappings { 0 };
    // Moves whenever a result lands or is dropped and whenever pending legs are invalidated: the
    // only things besides the source and the key that change what update() would do.
    std::atomic<unsigned long long> changes { 0 };
    std::mutex callbackMutex;
    std::function<void()> callback;

    void notifyLanded()
    {
        std::lock_guard<std::mutex> lock(callbackMutex);
        if (callback) {
            callback();
        }
    }
};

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
    }

    Key key;
    key.chainHash = request.chain.hash();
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
    // Nothing a pass reads has moved since the copy was last made, so its cost must not grow with
    // the number of primitives.
    const bool onlyLandings = !rebuilt && !keyChanged && _upToDate && (source.buildId() == _assembledBuildId);
    _deferred = false;
    if (onlyLandings && (_state->changes.load() == _seenChanges)) {
        return _mapped;
    }
    if (onlyLandings && request.mayDefer) {
        _deferred = true;
        _complete = false;

        return _mapped;
    }
    Key anyZoom = key;
    anyZoom.zoom = kAnyZoom;

    std::vector<MappedGeometryConstPtr> used(n);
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
                const bool unsettled = entry.geometry && (entry.geometry->pending || entry.provisional);
                const bool exact = entry.geometry && (entry.key == k) && (!unsettled || (entry.generation == _state->generation));
                if (exact) {
                    used[i] = entry.geometry;
                    provisional = provisional || entry.provisional;
                    continue;
                }
                complete = false;
                // A job from an older generation still lands, and lands provisional if its legs were
                // unsettled, so it is never replaced: a slow prepare would otherwise be restarted by
                // every overlayMapChanged and its result dropped, and the mapping would never land.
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
                } else if ((i < _used.size()) && _used[i] && (i < _usedTypes.size()) && (_usedTypes[i] == primitives[i].type)) {
                    used[i] = _used[i];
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
        // Jobs map a copy, since the source is rebuilt on this thread while they run. One copy
        // per build serves every key, so a change of chain, time or zoom copies nothing.
        if (!_snapshot) {
            _snapshot = std::make_shared<const OverlayDrawList>(source);
        }
        const std::shared_ptr<const OverlayDrawList> work = _snapshot;
        std::vector<U64> hashes;
        std::vector<Key> keys;
        hashes.reserve(todo.size());
        keys.reserve(todo.size());
        for (std::size_t i : todo) {
            hashes.push_back(_hashes[i]);
            keys.push_back(_zoomDependent[i] ? key : anyZoom);
        }
        const std::shared_ptr<State> state = _state;
        const unsigned long long epoch = state->epoch.load();
        const Request req = request;
        OverlayDrawProbe::noteJobStarted();
        (void)QtConcurrent::run([state, work, todo, hashes, keys, req, epoch, job, generation]() {
            const bool probing = OverlayDrawProbe::jobsEnabled();
            OverlayDrawProbe::JobRecord record;
            if (probing) {
                record.id = job;
                record.startMs = OverlayDrawProbe::nowMs();
                record.prims = (int)todo.size();
                for (std::size_t i : todo) {
                    record.points += (unsigned long long)work->primitives()[i].count;
                }
            }
            const std::size_t count = hashes.size();
            std::vector<MappedGeometryConstPtr> results(count);
            std::atomic<unsigned long long> evals(0);
            OverlayPointMap::PreparedOverlayMapChainConstPtr prepared;
            if (state->epoch.load() == epoch) {
                prepared = req.chain.prepare(req.time, req.view, probing ? &record.prepare : 0);
            }
            double mapStartMs = 0.;
            if (probing) {
                mapStartMs = OverlayDrawProbe::nowMs();
                record.prepareMs = mapStartMs - record.startMs;
            }
            // A leg still waiting on its image moves no point yet; its results are drawn but are
            // made again once the node says its map arrived.
            const bool settled = !prepared || prepared->settled();
            if (prepared) {
                parallelForOnGlobalPool((int)count, QThreadPool::globalInstance()->maxThreadCount(), [&](int i) {
                    if (state->epoch.load() != epoch) {
                        return;
                    }
                    const unsigned long long before = OverlayPointMap::threadEvaluations();
                    results[i] = mapGeometry(*prepared, *work, work->primitives()[todo[i]], req.tolerancePx, req.pixelsPerUnit);
                    evals.fetch_add(OverlayPointMap::threadEvaluations() - before);
                    state->mappings.fetch_add(1);
                });
            }
            if (probing && prepared) {
                record.mapMs = OverlayDrawProbe::nowMs() - mapStartMs;
                record.evals = evals.load();
            }
            bool landed = false;
            bool abandoned = false;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                const bool current = (state->epoch.load() == epoch);
                for (std::size_t i = 0; i < count; ++i) {
                    std::unordered_map<U64, State::Entry>::iterator it = state->entries.find(hashes[i]);
                    if ((it == state->entries.end()) || !it->second.inFlight || (it->second.inFlightJob != job)) {
                        continue;
                    }
                    it->second.inFlight = false;
                    if (current && results[i]) {
                        it->second.key = keys[i];
                        it->second.geometry = results[i];
                        it->second.generation = generation;
                        it->second.provisional = !settled;
                        landed = true;
                    } else if (!current) {
                        abandoned = true;
                    }
                }
                state->changes.fetch_add(1);
                --state->running;
            }
            state->idle.notify_all();
            if (probing) {
                record.endMs = OverlayDrawProbe::nowMs();
                record.settled = settled;
                record.outcome = landed ? "landed" : (abandoned ? "abandoned" : "dropped");
                OverlayDrawProbe::noteJob(record);
            }
            if (landed || abandoned) {
                state->notifyLanded();
            }
        });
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

    // Same primitives, drawn the same, from the same mappings: the copy only follows the source's id.
    if ((used == _used) && (_contentHashes == _assembledContent) && (types == _usedTypes) && !_mapped.primitives().empty()) {
        _assembledBuildId = source.buildId();

        return _mapped;
    }
    ++_assemblies;
    _mapped.clear();
    _anchors.clear();
    const std::vector<ListPoint>& points = source.points();
    for (std::size_t i = 0; i < n; ++i) {
        if (!used[i]) {
            continue;
        }
        const Primitive& p = primitives[i];
        const MappedGeometry& g = *used[i];
        if (!appendMapped(source, p, g, &_mapped) || g.runs.empty()) {
            continue;
        }
        const bool anchors = (p.type == OverlayDrawList::ePrimitiveTypePoints) || (p.type == OverlayDrawList::ePrimitiveTypeHandle) || (p.type == OverlayDrawList::ePrimitiveTypeAnchoredShape);
        if (!anchors) {
            continue;
        }
        for (std::size_t j = 0; (j < g.runs[0].size()) && (j < g.sourceIndices.size()); ++j) {
            // A fallback mapped from an earlier version of this primitive may have more points.
            if (g.sourceIndices[j] < p.count) {
                _anchors.push_back(std::make_pair(g.runs[0][j], points[p.first + g.sourceIndices[j]]));
            }
        }
    }
    _used.swap(used);
    _usedTypes.swap(types);
    _assembledContent = _contentHashes;
    _assembledBuildId = source.buildId();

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
