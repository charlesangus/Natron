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

#include "SceneHover.h"

#include <algorithm>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/Geo/GeoTopology.h"

NATRON_NAMESPACE_ENTER

namespace {

const long long kBusyBackOffLimitMs = 1000;

bool
pointAt(const GeoDetail& detail,
        GeoIndex index,
        std::array<double, 3>* position)
{
    if ((index < 0) || (index >= detail.pointCount())) {
        return false;
    }
    const GeoOffset offset = detail.pointMap().offsetFromIndex(index);
    if (offset == GeoIndexMap::kInvalidOffset) {
        return false;
    }
    *position = detail.pointPosition(offset);

    return true;
}

void
addPrimitive(const GeoDetail& detail,
             GeoIndex index,
             SceneHoverShape* shape)
{
    if ((index < 0) || (index >= detail.primitiveCount())) {
        return;
    }
    const GeoOffset primitive = detail.primitiveMap().offsetFromIndex(index);
    if (primitive == GeoIndexMap::kInvalidOffset) {
        return;
    }
    const GeoPrimitiveTypeEnum type = detail.primitiveType(primitive);
    if (geoPrimitiveIsPacked(type)) {
        const GeoBounds bounds = geoPackedWorldBounds(detail, primitive);
        const std::vector<std::array<double, 3>> box = sceneHoverBoxSegments(bounds.min, bounds.max);
        shape->segments.insert(shape->segments.end(), box.begin(), box.end());

        return;
    }
    const GeoVertexRange range = detail.primitiveVertices(primitive);
    std::vector<std::array<double, 3>> corners;
    for (GeoOffset i = 0; i < range.count; ++i) {
        const GeoOffset point = detail.vertexPoint(range.start + i);
        if (point != GeoIndexMap::kInvalidOffset) {
            corners.push_back(detail.pointPosition(point));
        }
    }
    if (corners.empty()) {
        return;
    }
    if (corners.size() == 1) {
        shape->points.push_back(corners.front());

        return;
    }
    const bool closed = (type == eGeoPrimitivePolygon);
    const std::size_t n = corners.size();
    for (std::size_t i = 0; i < (closed ? n : n - 1); ++i) {
        shape->segments.push_back(corners[i]);
        shape->segments.push_back(corners[(i + 1) % n]);
    }
    if (closed && (n >= 3)) {
        shape->corners.insert(shape->corners.end(), corners.begin(), corners.end());
        shape->counts.push_back(int(n));
    }
}

} // namespace

SceneHoverShape
sceneHoverShape(const GeoDetail& detail,
                const GeoComponentSelection& selection)
{
    SceneHoverShape shape;
    switch (selection.type) {
    case eGeoComponentPoints:
        for (const GeoIndex index : selection.elements) {
            std::array<double, 3> p;
            if (pointAt(detail, index, &p)) {
                shape.points.push_back(p);
            }
        }
        break;
    case eGeoComponentEdges:
        for (const GeoEdge& edge : selection.edges) {
            std::array<double, 3> a, b;
            if (pointAt(detail, edge.p0, &a) && pointAt(detail, edge.p1, &b)) {
                shape.segments.push_back(a);
                shape.segments.push_back(b);
            }
        }
        break;
    case eGeoComponentPrimitives:
        for (const GeoIndex index : selection.elements) {
            addPrimitive(detail, index, &shape);
        }
        break;
    default:
        break;
    }

    return shape;
}

std::vector<std::array<double, 3>>
sceneHoverBoxSegments(const std::array<double, 3>& low,
                      const std::array<double, 3>& high)
{
    std::vector<std::array<double, 3>> segments;
    for (int i = 0; i < 3; ++i) {
        if (!(low[i] <= high[i])) {
            return segments;
        }
    }
    const auto corner = [&](int bits) {
        return std::array<double, 3> { (bits & 1) ? high[0] : low[0], (bits & 2) ? high[1] : low[1], (bits & 4) ? high[2] : low[2] };
    };
    for (int bits = 0; bits < 8; ++bits) {
        for (int axis = 0; axis < 3; ++axis) {
            const int bit = 1 << axis;
            if (!(bits & bit)) {
                segments.push_back(corner(bits));
                segments.push_back(corner(bits | bit));
            }
        }
    }

    return segments;
}

SceneHoverThrottle::SceneHoverThrottle(int intervalMs)
    : _intervalMs(std::max(0, intervalMs))
{
}

int
SceneHoverThrottle::delay(long long now) const
{
    if (!_pickedOnce) {
        return 0;
    }

    const int wait = interval();
    const long long backOff = std::max<long long>(0, _retryAt - now);

    return int(std::max<long long>(std::clamp<long long>(_lastPick + wait - now, 0, wait), backOff));
}

int
SceneHoverThrottle::interval() const
{
    return std::max(_intervalMs, std::min(2 * _costMs, 1000));
}

int
SceneHoverThrottle::moved(int x,
                          int y,
                          long long now)
{
    if ((x != _x) || (y != _y)) {
        ++_generation;
    }
    _inside = true;
    _x = x;
    _y = y;
    if (_suspended) {
        return -1;
    }
    // What is shown was picked here, whatever is in flight for elsewhere.
    if (!_owed && _pickedValid && (x == _pickedX) && (y == _pickedY)) {
        return -1;
    }
    _owed = true;

    return _inFlight ? -1 : delay(now);
}

bool
SceneHoverThrottle::due(long long now) const
{
    return _owed && !_suspended && !_inFlight && (delay(now) == 0);
}

unsigned long long
SceneHoverThrottle::sent(long long now)
{
    _inFlight = true;
    _owed = false;
    _sentX = _x;
    _sentY = _y;
    _sentAt = now;

    return _generation;
}

bool
SceneHoverThrottle::arrived(unsigned long long ticket,
                            long long now,
                            int costMs)
{
    _inFlight = false;
    _costMs = std::max(0, costMs);
    // The interval runs from when the pick started running, not from when it was queued.
    _lastPick = std::max(_sentAt, now - _costMs);
    _pickedOnce = true;
    _busyStreak = 0;
    _retryAt = 0;
    if (ticket != _generation) {
        return false;
    }
    _owed = false;
    _pickedValid = true;
    _pickedX = _sentX;
    _pickedY = _sentY;

    return true;
}

int
SceneHoverThrottle::arrivedBusy(long long now,
                                int costMs)
{
    _inFlight = false;
    _costMs = std::max(0, costMs);
    _lastPick = std::max(_sentAt, now - _costMs);
    _pickedOnce = true;
    _pickedValid = false;
    if (!_inside || _suspended) {
        return -1;
    }
    // Each busy result in a row doubles the wait: whatever holds the stage may hold it for long,
    // and each pick sent meanwhile holds the frames for nothing.
    _busyStreak = std::min(_busyStreak + 1, 8);
    _retryAt = now + std::min<long long>((long long)interval() << (_busyStreak - 1), kBusyBackOffLimitMs);
    _owed = true;

    return delay(now);
}

void
SceneHoverThrottle::picked(long long now,
                           int costMs)
{
    _costMs = std::max(0, costMs);
    _owed = false;
    _pickedValid = true;
    _pickedOnce = true;
    _pickedX = _x;
    _pickedY = _y;
    _lastPick = now;
    _busyStreak = 0;
    _retryAt = 0;
}

int
SceneHoverThrottle::untilDue(long long now) const
{
    if (!_owed || _suspended || _inFlight) {
        return -1;
    }

    return delay(now);
}

int
SceneHoverThrottle::retryDelay(long long now) const
{
    return std::max(interval(), delay(now));
}

void
SceneHoverThrottle::suspend()
{
    ++_generation;
    _suspended = true;
    _owed = false;
    _pickedValid = false;
    _busyStreak = 0;
    _retryAt = 0;
}

int
SceneHoverThrottle::resume(int x,
                           int y,
                           long long now)
{
    _suspended = false;
    _pickedValid = false;

    return moved(x, y, now);
}

void
SceneHoverThrottle::left()
{
    ++_generation;
    _inside = false;
    _owed = false;
    _pickedValid = false;
    _busyStreak = 0;
    _retryAt = 0;
}

int
SceneHoverThrottle::invalidate(long long now)
{
    ++_generation;
    _pickedValid = false;
    if (!_inside || _suspended) {
        return -1;
    }
    _owed = true;

    return _inFlight ? -1 : delay(now);
}

NATRON_NAMESPACE_EXIT
