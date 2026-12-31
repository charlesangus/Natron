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

#ifndef Gui_SceneHover_h
#define Gui_SceneHover_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <vector>

#include "Engine/Nodes/Geometry/GeoViewerLayer.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What a click would pick under the resting pointer, in world space, for a 3D view to draw
 * at half strength: points as markers, edges and outlines as segments, and faces filled faintly.
 **/
struct SceneHoverShape {
    std::vector<std::array<double, 3>> points;
    // Pairs of ends, one segment after the other.
    std::vector<std::array<double, 3>> segments;
    // Each face's corners, one face after the other; counts holds how many each has.
    std::vector<std::array<double, 3>> corners;
    std::vector<int> counts;

    bool empty() const
    {
        return points.empty() && segments.empty() && counts.empty();
    }

    bool operator==(const SceneHoverShape&) const = default;
};

/**
 * @brief The shape of @p selection's components of @p detail, whose positions are the world
 * space the view draws in: a point's position; an edge's ends; a polygon's corners and outline,
 * a polyline's segments, and a packed primitive's world bounds. Indices the detail lacks are
 * skipped.
 **/
SceneHoverShape sceneHoverShape(const GeoDetail& detail,
                                const GeoComponentSelection& selection);

/**
 * @brief The twelve edges of the box from @p low to @p high as segments, for a prim under the
 * pointer in the Objects pick mode. None for an empty box.
 **/
std::vector<std::array<double, 3>> sceneHoverBoxSegments(const std::array<double, 3>& low,
                                                         const std::array<double, 3>& high);

/**
 * @brief When a 3D view picks again what is under the pointer: at most once per interval as the
 * pointer moves, never while a button is down or the view navigates, and not again for a
 * position already picked until something invalidates it. A pick that took long stretches the
 * interval to twice its cost, up to a second, so that a heavy scene keeps the pointer moving.
 * Times are in milliseconds of any steady clock.
 **/
class SceneHoverThrottle {
public:
    explicit SceneHoverThrottle(int intervalMs = 50);

    /**
     * @brief The pointer is at (@p x, @p y). Returns the milliseconds until a pick is due, 0 for
     * now, or -1 when none is: suspended, or the position was picked last and nothing changed.
     **/
    int moved(int x, int y, long long now);

    // A pick is owed and its interval has passed.
    bool due(long long now) const;

    // The pick of the owed position ran, taking costMs; the next waits out the interval.
    void picked(long long now,
                int costMs = 0);

    // The interval in force: the one given, stretched by the cost of the last pick.
    int interval() const;

    // The milliseconds until a pick, owed and found busy, is tried again.
    int retryDelay(long long now) const;

    // A button press, a drag or a navigation: nothing is picked until resume().
    void suspend();

    // Picks resume, at the position given, owed at once.
    int resume(int x, int y, long long now);

    // The pointer left the view: nothing is owed and the last position is forgotten.
    void left();

    // The scene, the view or the pick mode changed: the last position is picked again if the pointer is over the view.
    int invalidate(long long now);

    bool isSuspended() const
    {
        return _suspended;
    }

    bool isOwed() const
    {
        return _owed;
    }

    int x() const
    {
        return _x;
    }

    int y() const
    {
        return _y;
    }

private:
    int delay(long long now) const;

    int _intervalMs;
    int _costMs = 0;
    bool _inside = false;
    bool _suspended = false;
    bool _owed = false;
    bool _pickedValid = false;
    bool _pickedOnce = false;
    int _x = 0;
    int _y = 0;
    int _pickedX = 0;
    int _pickedY = 0;
    long long _lastPick = 0;
};

/**
 * @brief Whether Storm's pick pass is built for what draws now. Storm builds the pass's draw
 * batches and pick shaders at an engine's first pick, and again once a budget changes what draws:
 * seconds on a large scene, which a pick the main thread waits for would spend with the UI frozen.
 * changed() is called where that happens and built() where a pick ran, both on the thread holding
 * the engine; isCold() may be asked from any thread.
 **/
class ScenePickPassState {
public:
    // What draws changed in a way the pass's batches follow.
    void changed()
    {
        _changed.fetch_add(1);
    }

    // Read before a pick runs, and passed to built() once it has.
    unsigned long long epoch() const
    {
        return _changed.load();
    }

    void built(unsigned long long epoch);

    bool isCold() const
    {
        return _built.load() != _changed.load();
    }

private:
    std::atomic<unsigned long long> _changed { 0 };
    std::atomic<unsigned long long> _built { 0 };
};

enum ScenePickPassActionEnum {
    // Pick now, waiting for it.
    eScenePickPassPick,
    // Come back busy: a pick nobody waits for is building the pass.
    eScenePickPassWait,
    // Start that pick, then come back busy.
    eScenePickPassWarm
};

/**
 * @brief What a pick the main thread would wait for does. Without a render thread the engine is
 * the widget's, and nothing can build the pass off the main thread, so it picks.
 **/
ScenePickPassActionEnum scenePickPassAction(bool renderThread,
                                            bool cold,
                                            bool warming);

NATRON_NAMESPACE_EXIT

#endif // Gui_SceneHover_h
