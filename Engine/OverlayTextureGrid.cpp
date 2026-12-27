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

#include "OverlayTextureGrid.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>

#include <QThreadPool>
#include <QtConcurrentRun>

#include "Engine/PoolParallelFor.h"

NATRON_NAMESPACE_ENTER

namespace OverlayTextureGrid {
namespace {
    struct Sample {
        OverlayPointMap::Result result = OverlayPointMap::eUnmappable;
        Point p;

        bool usable() const
        {
            return OverlayPointMap::isUsable(result) && std::isfinite(p.x) && std::isfinite(p.y);
        }
    };

    Point
    makePoint(double x,
              double y)
    {
        Point p;

        p.x = x;
        p.y = y;

        return p;
    }

    Sample
    sampleAt(const TexelMapFn& fn,
             double u,
             double v)
    {
        Sample s;
        const Point uv = makePoint(u, v);

        s.p = uv;
        s.result = fn(uv, &s.p);

        return s;
    }

    struct Builder {
        const TexelMapFn& fn;
        const BuildOptions& options;

        void emit(double u0,
                  double v0,
                  double u1,
                  double v1,
                  const Sample corner[4],
                  int depth,
                  std::vector<Quad>* out) const
        {
            const double uc = 0.5 * (u0 + u1);
            const double vc = 0.5 * (v0 + v1);
            const bool allCorners = corner[0].usable() && corner[1].usable() && corner[2].usable() && corner[3].usable();
            const Sample centre = sampleAt(fn, uc, vc);
            bool flat = false;

            if (allCorners && centre.usable()) {
                const double ax = 0.25 * (corner[0].p.x + corner[1].p.x + corner[2].p.x + corner[3].p.x);
                const double ay = 0.25 * (corner[0].p.y + corner[1].p.y + corner[2].p.y + corner[3].p.y);
                flat = std::hypot(centre.p.x - ax, centre.p.y - ay) * options.pixelsPerUnit <= options.tolerancePx;
            }
            if (flat || ((depth >= options.maxDepth) && allCorners)) {
                Quad q;
                const double us[4] = { u0, u1, u1, u0 };
                const double vs[4] = { v0, v0, v1, v1 };
                for (int k = 0; k < 4; ++k) {
                    q.position[k] = corner[k].p;
                    q.texel[k] = makePoint(us[k], vs[k]);
                }
                out->push_back(q);

                return;
            }
            if (depth >= options.maxDepth) {
                return;
            }
            // Corners in the order bottom-left, bottom-right, top-right, top-left.
            const Sample bottom = sampleAt(fn, uc, v0);
            const Sample right = sampleAt(fn, u1, vc);
            const Sample top = sampleAt(fn, uc, v1);
            const Sample left = sampleAt(fn, u0, vc);
            const Sample c0[4] = { corner[0], bottom, centre, left };
            const Sample c1[4] = { bottom, corner[1], right, centre };
            const Sample c2[4] = { centre, right, corner[2], top };
            const Sample c3[4] = { left, centre, top, corner[3] };
            emit(u0, v0, uc, vc, c0, depth + 1, out);
            emit(uc, v0, u1, vc, c1, depth + 1, out);
            emit(uc, vc, u1, v1, c2, depth + 1, out);
            emit(u0, vc, uc, v1, c3, depth + 1, out);
        }
    };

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

    struct Key {
        U64 chainHash = 0;
        double time = 0.;
        int view = 0;
        int zoom = 0;
        int width = 0;
        int height = 0;
        U64 layout = 0;

        bool operator==(const Key& o) const
        {
            return (chainHash == o.chainHash) && (time == o.time) && (view == o.view) && (zoom == o.zoom) && (width == o.width) && (height == o.height) && (layout == o.layout);
        }

        bool sameLayout(const Key& o) const
        {
            return (layout == o.layout) && (width == o.width) && (height == o.height);
        }
    };

    Key
    makeKey(const GridMapper::Request& r)
    {
        Key k;
        const Transform::Matrix3x3& m = r.sourceFromTexel;
        U64 layout = 0;

        k.chainHash = r.chain.hash();
        k.time = r.time;
        k.view = (int)r.view;
        k.zoom = (r.pixelsPerUnit > 0.) ? (int)std::lround(4. * std::log2(r.pixelsPerUnit)) : 0;
        k.width = r.width;
        k.height = r.height;
        for (double v : { m.a, m.b, m.c, m.d, m.e, m.f, m.g, m.h, m.i }) {
            layout = mixHash(layout, v);
        }
        k.layout = layout;

        return k;
    }
} // anon namespace

std::shared_ptr<Grid>
buildGrid(const TexelMapFn& fn,
          const BuildOptions& options,
          const std::function<bool()>& cancelled)
{
    const int n = std::max(1, options.cells);
    const int side = n + 1;
    std::vector<Sample> lattice((std::size_t)side * side);
    std::atomic<bool> aborted { false };
    const int threads = QThreadPool::globalInstance()->maxThreadCount();

    // The lattice is sampled once and shared by the cells that meet at each point.
    parallelForOnGlobalPool(side * side, threads, [&](int index) {
        if (aborted.load() || (cancelled && cancelled())) {
            aborted = true;

            return;
        }
        const int i = index % side;
        const int j = index / side;
        lattice[index] = sampleAt(fn, (double)i / n, (double)j / n);
    });
    if (aborted.load()) {
        return std::shared_ptr<Grid>();
    }

    const Builder builder = { fn, options };
    std::vector<std::vector<Quad>> perCell((std::size_t)n * n);
    parallelForOnGlobalPool(n * n, threads, [&](int index) {
        if (aborted.load() || (cancelled && cancelled())) {
            aborted = true;

            return;
        }
        const int i = index % n;
        const int j = index / n;
        const Sample corner[4] = {
            lattice[(std::size_t)j * side + i],
            lattice[(std::size_t)j * side + i + 1],
            lattice[(std::size_t)(j + 1) * side + i + 1],
            lattice[(std::size_t)(j + 1) * side + i]
        };
        builder.emit((double)i / n, (double)j / n, (double)(i + 1) / n, (double)(j + 1) / n, corner, 0, &perCell[index]);
    });
    if (aborted.load()) {
        return std::shared_ptr<Grid>();
    }

    std::shared_ptr<Grid> grid = std::make_shared<Grid>();
    for (const std::vector<Quad>& quads : perCell) {
        grid->quads.insert(grid->quads.end(), quads.begin(), quads.end());
    }

    return grid;
}

bool
sourceFromTexel(const Transform::Matrix3x3& sourceToClip,
                Transform::Matrix3x3* result)
{
    const double det = Transform::matDeterminant(sourceToClip);

    if (!std::isfinite(det) || (std::abs(det) < 1e-14)) {
        return false;
    }
    const Transform::Matrix3x3 clipFromTexel(2., 0., -1.,
                                             0., 2., -1.,
                                             0., 0., 1.);
    *result = Transform::matMul(Transform::matInverse(sourceToClip, det), clipFromTexel);

    return true;
}

struct GridMapper::State {
    std::mutex mutex;
    GridConstPtr landed;
    Key landedKey;
    bool landedPending = false;
    unsigned long long landedGeneration = 0;
    bool building = false;
    Key buildingKey;
    unsigned long long buildingGeneration = 0;
    bool hasQueued = false;
    Request queued;
    Key queuedKey;
    unsigned long long queuedGeneration = 0;
    unsigned long long generation = 0;
    int running = 0;
    std::condition_variable idle;
    std::atomic<unsigned long long> epoch { 0 };
    // A build runs while its serial is the latest one handed out.
    std::atomic<unsigned long long> serial { 0 };
    std::atomic<unsigned long long> builds { 0 };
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

namespace {
    // Called with state->mutex held.
    void
    launchLocked(const std::shared_ptr<GridMapper::State>& state,
                 const GridMapper::Request& request,
                 const Key& key)
    {
        const unsigned long long epoch = state->epoch.load();
        const unsigned long long serial = state->serial.fetch_add(1) + 1;
        const unsigned long long generation = state->generation;

        state->building = true;
        state->buildingKey = key;
        state->buildingGeneration = generation;
        ++state->running;
        (void)QtConcurrent::run([state, request, key, epoch, serial, generation]() {
            const std::function<bool()> cancelled = [state, epoch, serial]() {
                return (state->epoch.load() != epoch) || (state->serial.load() != serial);
            };
            std::shared_ptr<Grid> grid;
            const OverlayPointMap::PreparedOverlayMapChainConstPtr prepared = cancelled() ? OverlayPointMap::PreparedOverlayMapChainConstPtr() : request.chain.prepare(request.time, request.view);
            if (prepared) {
                std::atomic<bool> pending { false };
                const Transform::Matrix3x3 sourceFromTexel = request.sourceFromTexel;
                const TexelMapFn fn = [&prepared, &pending, sourceFromTexel](const Point& uv, Point* position) {
                    const Transform::Matrix3x3& m = sourceFromTexel;
                    const double w = m.g * uv.x + m.h * uv.y + m.i;
                    if (!(std::abs(w) > 1e-12)) {
                        return OverlayPointMap::eUnmappable;
                    }
                    Point source;
                    source.x = (m.a * uv.x + m.b * uv.y + m.c) / w;
                    source.y = (m.d * uv.x + m.e * uv.y + m.f) / w;
                    *position = source;
                    bool pendingLegs = false;
                    const OverlayPointMap::Result r = prepared->mapPoint(source, position, 0, &pendingLegs);
                    if (pendingLegs) {
                        pending = true;
                    }

                    return r;
                };
                BuildOptions options;
                options.cells = request.cells;
                options.maxDepth = request.maxDepth;
                options.tolerancePx = request.tolerancePx;
                options.pixelsPerUnit = request.pixelsPerUnit;
                grid = buildGrid(fn, options, cancelled);
                if (grid) {
                    grid->pending = pending.load();
                    state->builds.fetch_add(1);
                }
            }
            bool landed = false;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                const bool current = (state->epoch.load() == epoch);
                state->building = false;
                if (current && grid) {
                    state->landed = grid;
                    state->landedKey = key;
                    state->landedPending = grid->pending;
                    state->landedGeneration = generation;
                    landed = true;
                }
                --state->running;
                if (current && !state->building && state->hasQueued) {
                    state->hasQueued = false;
                    launchLocked(state, state->queued, state->queuedKey);
                }
            }
            state->idle.notify_all();
            if (landed) {
                state->notifyLanded();
            }
        });
    }
} // anon namespace

GridMapper::GridMapper()
    : _state(std::make_shared<State>())
{
}

GridMapper::~GridMapper()
{
    // A running build holds the state and finishes into it; only its callback must not outlive us.
    _state->epoch.fetch_add(1);
    std::lock_guard<std::mutex> lock(_state->callbackMutex);
    _state->callback = std::function<void()>();
}

void
GridMapper::setLandedCallback(const std::function<void()>& callback)
{
    std::lock_guard<std::mutex> lock(_state->callbackMutex);
    _state->callback = callback;
}

void
GridMapper::invalidatePending()
{
    std::lock_guard<std::mutex> lock(_state->mutex);
    ++_state->generation;
}

GridConstPtr
GridMapper::update(const Request& request)
{
    const Key key = makeKey(request);
    std::lock_guard<std::mutex> lock(_state->mutex);
    State& s = *_state;
    const bool exact = s.landed && (s.landedKey == key) && (!s.landedPending || (s.landedGeneration == s.generation));

    if (exact) {
        _complete = true;

        return s.landed;
    }
    _complete = false;
    if (s.building && (s.buildingKey == key) && (s.buildingGeneration == s.generation)) {
        // On its way.
    } else if (s.hasQueued && (s.queuedKey == key) && (s.queuedGeneration == s.generation)) {
        // Next in line.
    } else if (s.building) {
        // The build under way answers an older request: stop it, and start this one when it ends.
        s.queued = request;
        s.queuedKey = key;
        s.queuedGeneration = s.generation;
        s.hasQueued = true;
        s.serial.fetch_add(1);
    } else {
        launchLocked(_state, request, key);
    }

    return (s.landed && s.landedKey.sameLayout(key)) ? s.landed : GridConstPtr();
}

bool
GridMapper::waitForIdle(int timeoutMs) const
{
    std::unique_lock<std::mutex> lock(_state->mutex);

    return _state->idle.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] { return _state->running == 0; });
}

unsigned long long
GridMapper::buildCount() const
{
    return _state->builds.load();
}
} // namespace OverlayTextureGrid

NATRON_NAMESPACE_EXIT
