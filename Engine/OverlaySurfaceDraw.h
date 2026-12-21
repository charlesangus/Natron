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

#ifndef Engine_OverlaySurfaceDraw_h
#define Engine_OverlaySurfaceDraw_h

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

NATRON_NAMESPACE_ENTER

/**
 * @brief Drawing an overlay draw list on the surfaces its image is projected or textured onto,
 * through a PreparedSurfacePath. Curves are sampled in the overlay's space and traced across the
 * surfaces in world space; a curve breaks where a sample has no surface point or where neighbouring
 * samples land far apart (a seam, or the edge of one of several surfaces). Points, handles, text and
 * anchored shapes keep their screen size and move with their anchor. Every surface point is drawn;
 * those hidden from the view, or behind the one nearest the projector, are faint.
 **/
namespace OverlaySurfaceDraw {
// The share of its alpha a faint part keeps.
const float kFaintAlpha = 0.3f;

// A traced piece of a curve primitive of the source list, in world space.
struct WorldLine {
    std::size_t primitive = 0;
    std::vector<OverlayPointMap::SurfacePoint> points;
    bool nearest = true;
    OverlayColor color;
    float width = 1.f;
};

// A surface point of a vertex of a point, handle, text or anchored-shape primitive.
struct WorldAnchor {
    std::size_t primitive = 0;
    OverlayPointMap::SurfacePoint point;
    OverlayDrawList::Point source;
    bool nearest = true;
    OverlayDrawList::PrimitiveTypeEnum type = OverlayDrawList::ePrimitiveTypePoints;
    OverlayColor color;
    float size = 1.f;
};

/**
 * @brief A list mapped onto the surfaces. view is the copy drawn in the viewed node's space when
 * the path has a view, and viewAnchors its anchors, mapped then source. pending: a leg was
 * pending and its part is left out.
 **/
struct Mapped {
    std::vector<WorldLine> lines;
    std::vector<WorldAnchor> anchors;
    OverlayDrawList view;
    std::vector<std::pair<OverlayDrawList::Point, OverlayDrawList::Point>> viewAnchors;
    bool pending = false;
};

typedef std::shared_ptr<const Mapped> MappedConstPtr;

// Maps list through path on the calling thread, sampling curves every step canonical units.
void mapList(const OverlayPointMap::PreparedSurfacePath& path,
             const OverlayDrawList& list,
             double step,
             Mapped* out);

// The colour a faint part of primitive is drawn with.
OverlayColor faintColor(const OverlayColor& color);

// A step whose sampling stays within about tolerancePx on a screen of pixelsPerUnit, rounded to a power of two so that small zooms keep a mapping.
double stepFor(double pixelsPerUnit,
               double tolerancePx);

/**
 * @brief Keeps one draw list's mapping onto the surfaces for a viewer. Mapping runs on the global
 * thread pool, never on the thread calling update(), which returns the last mapping landed until
 * the new one has: an edit drawn during a drag lags it by a mapping at most. A mapper may be
 * destroyed while its mapping runs.
 **/
class Mapper {
public:
    Mapper();

    ~Mapper();

    Mapper(const Mapper&) = delete;
    Mapper& operator=(const Mapper&) = delete;

    // Called on a pool thread when a mapping lands; it should only post a redraw.
    void setLandedCallback(const std::function<void()>& callback);

    // The mapping of source through path at step as far as it has landed, null before any has. A
    // source rebuilt with the same content keeps its mapping.
    MappedConstPtr update(const OverlayDrawList& source,
                          const OverlayPointMap::PreparedSurfacePathConstPtr& path,
                          double step);

    MappedConstPtr mapped() const;

    // The mapping last returned is not yet the one asked for, or went through a pending leg.
    bool pending() const;

    // Mappings made through a pending leg are made again at the next update().
    void invalidatePending();

    struct State;

private:
    std::shared_ptr<State> _state;
    bool _pending = false;
};
} // namespace OverlaySurfaceDraw

NATRON_NAMESPACE_EXIT

#endif // Engine_OverlaySurfaceDraw_h
