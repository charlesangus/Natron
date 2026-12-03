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

#ifndef Engine_OverlayTextureGrid_h
#define Engine_OverlayTextureGrid_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/Transform.h"
#include "Engine/ViewIdx.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The fallback for an overlay that draws with raw GL: it is drawn into a texture the size
 * of the viewport, and the texture is drawn on a grid of quads whose corners are forward-mapped
 * through the chain. A texel is addressed by (u, v) in [0, 1]^2, the texture's own coordinates,
 * which are also the screen position over the viewport.
 **/
namespace OverlayTextureGrid {
const int kDefaultCells = 32;
const int kDefaultMaxDepth = 2;
const double kDefaultTolerancePx = 2.;

struct Quad {
    // Corners in order around the quad, where they are drawn and the texel they show.
    Point position[4];
    Point texel[4];
};

struct Grid {
    std::vector<Quad> quads;
    // A leg was pending and moved no point.
    bool pending = false;
};

typedef std::shared_ptr<const Grid> GridConstPtr;

/**
 * @brief Maps the texel at uv to where its content is drawn.
 **/
typedef std::function<OverlayPointMap::Result(const Point& uv, Point* position)> TexelMapFn;

struct BuildOptions {
    int cells = kDefaultCells;
    // A cell is split in four, down to maxDepth times, where its centre maps further than this many
    // screen pixels from the centre of its mapped corners, or where only some of its corners map.
    int maxDepth = kDefaultMaxDepth;
    double tolerancePx = kDefaultTolerancePx;
    // Screen pixels per unit of the mapped positions.
    double pixelsPerUnit = 1.;
};

/**
 * @brief The quads of the cells over [0, 1]^2 whose corners all map. fn is called from several
 * threads at once. cancelled, when given, is polled between cells, and a cancelled build returns
 * null.
 **/
std::shared_ptr<Grid> buildGrid(const TexelMapFn& fn,
                                const BuildOptions& options,
                                const std::function<bool()>& cancelled = std::function<bool()>());

/**
 * @brief The matrix taking a texel to the source point the overlay draws there: the inverse of
 * the source-to-clip transform (the 3x3 acting on x, y and w of the projection times the model
 * view times the overlay's matrix) after the clip-to-texture scale. False when it is singular.
 **/
bool sourceFromTexel(const Transform::Matrix3x3& sourceToClip,
                     Transform::Matrix3x3* sourceFromTexel);

/**
 * @brief Keeps the grid of one overlay for a viewer. Building runs on the global thread pool and
 * never on the thread calling update(), which only looks the result up. Grids are keyed by chain
 * hash, time, view, zoom bucket, viewport size and the texel-to-source layout, so a pan makes a
 * new one. Until it lands, update() returns the last grid whose layout and size are the current
 * ones, which only differs in the chain, time, view or zoom, and null otherwise.
 *
 * update() and the queries are called from one thread; the building runs on others. A grid
 * mapper may be destroyed with a build running: it finishes and its result is dropped.
 **/
class GridMapper {
public:
    struct Request {
        OverlayPointMap::OverlayMapChain chain;
        double time = 0.;
        ViewIdx view;
        int width = 0;
        int height = 0;
        // Screen pixels per canonical unit of the viewed space.
        double pixelsPerUnit = 1.;
        // Texel to source, as sourceFromTexel makes it.
        Transform::Matrix3x3 sourceFromTexel;
        int cells = kDefaultCells;
        int maxDepth = kDefaultMaxDepth;
        double tolerancePx = kDefaultTolerancePx;
    };

    GridMapper();

    ~GridMapper();

    GridMapper(const GridMapper&) = delete;
    GridMapper& operator=(const GridMapper&) = delete;

    /**
     * @brief Called on a pool thread whenever a grid lands; it should only post a redraw.
     **/
    void setLandedCallback(const std::function<void()>& callback);

    /**
     * @brief Starts building the grid for request unless it is built or building, replacing a
     * build of an older request that has not started, and returns the grid to draw: the one for
     * request, or the last one with the same layout and size, or null.
     **/
    GridConstPtr update(const Request& request);

    // The grid last returned is the one for the last request.
    bool complete() const
    {
        return _complete;
    }

    // A grid was built through a pending leg; it is built again at the next update().
    void invalidatePending();

    // Waits until no build runs; false after timeoutMs. For tests.
    bool waitForIdle(int timeoutMs) const;

    unsigned long long buildCount() const;

    struct State;

private:
    std::shared_ptr<State> _state;
    bool _complete = false;
};
} // namespace OverlayTextureGrid

NATRON_NAMESPACE_EXIT

#endif // Engine_OverlayTextureGrid_h
