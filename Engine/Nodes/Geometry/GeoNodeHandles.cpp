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

#include "GeoNodeHandles.h"

#include <algorithm>
#include <cmath>
#include <optional>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

typedef GeoNodeHandle::Vec3 Vec3;

const int kTranslateKind = 0;
const int kRotateKind = 1;
const int kScaleKind = 2;

int
partKind(int part)
{
    return part / 3;
}

int
partAxis(int part)
{
    return part % 3;
}

bool
isPart(int part)
{
    return (part >= 0) && (part < GeoNodeHandle::kNumParts);
}

bool
isPlanePart(int part)
{
    return (part >= GeoNodeHandle::kPlaneFirstPart) && (part < GeoNodeHandle::kUniformScalePart);
}

// The translate parts a plane part moves along: the axis after its own, then the one after that.
void
planeAxes(int part,
          int* first,
          int* second)
{
    const int axis = partAxis(part);
    *first = (axis + 1) % 3;
    *second = (axis + 2) % 3;
}

Vec3
linearPart(const GeoMatrix4& m,
           const Vec3& v)
{
    return { m[0] * v[0] + m[1] * v[1] + m[2] * v[2],
             m[4] * v[0] + m[5] * v[1] + m[6] * v[2],
             m[8] * v[0] + m[9] * v[1] + m[10] * v[2] };
}

Vec3
unit(int axis)
{
    Vec3 v { 0., 0., 0. };
    v[std::size_t(axis)] = 1.;

    return v;
}

Vec3
normalized(const Vec3& v)
{
    const double length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(length > 0.) || !std::isfinite(length)) {
        return v;
    }

    return { v[0] / length, v[1] / length, v[2] / length };
}

Vec3
negated(const Vec3& v)
{
    return { -v[0], -v[1], -v[2] };
}

GeoMatrix4
axisRotation(int axis,
             double degrees)
{
    std::array<double, 3> rotate { 0., 0., 0. };
    rotate[std::size_t(axis)] = degrees;

    return geoComposeTransform({ 0., 0., 0. }, rotate, { 1., 1., 1. }, { 0., 0., 0. }, eGeoRotateOrderXYZ);
}

// A right-handed turn by degrees about the unit direction about, through the origin.
GeoMatrix4
aboutRotation(const Vec3& about,
              double degrees)
{
    const double radians = degrees * M_PI / 180.;
    const double c = std::cos(radians);
    const double s = std::sin(radians);
    const double t = 1. - c;
    const double x = about[0], y = about[1], z = about[2];
    GeoMatrix4 m = geoMatrixIdentity();
    m[0] = t * x * x + c;
    m[1] = t * x * y - s * z;
    m[2] = t * x * z + s * y;
    m[4] = t * x * y + s * z;
    m[5] = t * y * y + c;
    m[6] = t * y * z - s * x;
    m[8] = t * x * z - s * y;
    m[9] = t * y * z + s * x;
    m[10] = t * z * z + c;

    return m;
}

std::optional<std::array<double, 9>>
invert3(const std::array<double, 9>& m)
{
    const double c00 = m[4] * m[8] - m[5] * m[7];
    const double c01 = m[5] * m[6] - m[3] * m[8];
    const double c02 = m[3] * m[7] - m[4] * m[6];
    const double det = m[0] * c00 + m[1] * c01 + m[2] * c02;
    if (!(std::abs(det) > 1e-12) || !std::isfinite(det)) {
        return std::nullopt;
    }
    const double inv = 1. / det;

    return std::array<double, 9> {
        c00 * inv,
        (m[2] * m[7] - m[1] * m[8]) * inv,
        (m[1] * m[5] - m[2] * m[4]) * inv,
        c01 * inv,
        (m[0] * m[8] - m[2] * m[6]) * inv,
        (m[2] * m[3] - m[0] * m[5]) * inv,
        c02 * inv,
        (m[1] * m[6] - m[0] * m[7]) * inv,
        (m[0] * m[4] - m[1] * m[3]) * inv,
    };
}

GeoNodeHandle::Binding
bind(const KnobDoublePtr& knob,
     int dimension,
     double factor,
     double time)
{
    GeoNodeHandle::Binding binding;
    binding.knob = knob;
    binding.dimension = dimension;
    binding.factor = factor;
    binding.value = knob->getValueAtTime(time, dimension);

    return binding;
}

// The bindings a drag of part writes, a plane's being those of its two translate parts.
std::vector<const GeoNodeHandle::Binding*>
partBindings(const GeoNodeHandle& handle,
             int part,
             bool pivotMode)
{
    std::vector<const GeoNodeHandle::Binding*> found;
    if (!isPart(part)) {
        return found;
    }
    std::vector<int> parts;
    if (isPlanePart(part)) {
        int first, second;
        planeAxes(part, &first, &second);
        parts = { first, second };
    } else if (handle.turnsAboutAxes && (partKind(part) == kRotateKind)) {
        parts = { 3, 4, 5 };
    } else {
        parts = { part };
    }
    for (int p : parts) {
        for (const GeoNodeHandle::Binding& b : handle.bindings[std::size_t(p)]) {
            found.push_back(&b);
        }
    }
    if (pivotMode && geoHandleOffersPivotPart(handle, part)) {
        for (const GeoNodeHandle::Binding& b : handle.pivot) {
            found.push_back(&b);
        }
    }

    return found;
}

// The pivot moved so the handle's frame moves by world, taken back through the linear part, with
// the translate taking up what that move would do to the geometry, so the geometry stays put.
bool
pivotMoveValues(const GeoNodeHandle& handle,
                const Vec3& world,
                std::vector<GeoHandleKnobValue>* values)
{
    const std::optional<std::array<double, 9>> inverse = invert3(handle.linear);
    if (!inverse) {
        return false;
    }
    const auto add = [values](const GeoNodeHandle::Binding& b, double value) {
        KnobDoublePtr knob = b.knob.lock();
        if (knob) {
            values->push_back(GeoHandleKnobValue { knob, b.dimension, value });
        }
    };
    const std::array<double, 9>& inv = *inverse;
    const std::array<double, 9>& l = handle.linear;
    Vec3 dp;
    for (int r = 0; r < 3; ++r) {
        dp[std::size_t(r)] = inv[std::size_t(r * 3)] * world[0] + inv[std::size_t(r * 3 + 1)] * world[1] + inv[std::size_t(r * 3 + 2)] * world[2];
    }
    for (int r = 0; r < 3; ++r) {
        const double moved = l[std::size_t(r * 3)] * dp[0] + l[std::size_t(r * 3 + 1)] * dp[1] + l[std::size_t(r * 3 + 2)] * dp[2];
        add(handle.pivot[std::size_t(r)], handle.pivot[std::size_t(r)].value + dp[std::size_t(r)]);
        const std::vector<GeoNodeHandle::Binding>& translate = handle.pivotTranslate[std::size_t(r)].empty() ? handle.bindings[std::size_t(r)] : handle.pivotTranslate[std::size_t(r)];
        for (const GeoNodeHandle::Binding& b : translate) {
            add(b, b.value - b.factor * (dp[std::size_t(r)] - moved));
        }
    }

    return !values->empty();
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

bool
geoHandleOffersPart(const GeoNodeHandle& handle,
                    int part)
{
    if (!isPart(part)) {
        return false;
    }
    if (isPlanePart(part)) {
        int first, second;
        planeAxes(part, &first, &second);

        return !handle.bindings[std::size_t(first)].empty() && !handle.bindings[std::size_t(second)].empty();
    }

    return !handle.bindings[std::size_t(part)].empty();
}

bool
geoHandleOffersPivotPart(const GeoNodeHandle& handle,
                         int part)
{
    if (!handle.hasPivot || !geoHandleOffersPart(handle, part)) {
        return false;
    }

    return (partKind(part) == kTranslateKind) || isPlanePart(part);
}

bool
geoHandlePartReadOnly(const GeoNodeHandle& handle,
                      int part,
                      bool pivotMode)
{
    for (const GeoNodeHandle::Binding* b : partBindings(handle, part, pivotMode)) {
        KnobDoublePtr knob = b->knob.lock();
        if (!knob || !knob->getExpression(b->dimension).empty()) {
            return true;
        }
    }

    return false;
}

bool
computeGeoHandleValues(const GeoNodeHandle& handle,
                       int part,
                       bool pivotMode,
                       double change,
                       double second,
                       std::vector<GeoHandleKnobValue>* values)
{
    values->clear();
    if (!geoHandleOffersPart(handle, part)) {
        return false;
    }
    const auto add = [values](const GeoNodeHandle::Binding& b, double value) {
        KnobDoublePtr knob = b.knob.lock();
        if (knob) {
            values->push_back(GeoHandleKnobValue { knob, b.dimension, value });
        }
    };

    if (pivotMode && geoHandleOffersPivotPart(handle, part)) {
        Vec3 world { 0., 0., 0. };
        const auto addAlong = [&handle, &world](int axis, double amount) {
            for (int k = 0; k < 3; ++k) {
                world[std::size_t(k)] += amount * handle.axes[std::size_t(axis)][std::size_t(k)];
            }
        };
        if (isPlanePart(part)) {
            int first, secondAxis;
            planeAxes(part, &first, &secondAxis);
            addAlong(first, change);
            addAlong(secondAxis, second);
        } else {
            addAlong(partAxis(part), change);
        }

        return pivotMoveValues(handle, world, values);
    }

    if (isPlanePart(part)) {
        int first, secondAxis;
        planeAxes(part, &first, &secondAxis);
        for (const GeoNodeHandle::Binding& b : handle.bindings[std::size_t(first)]) {
            add(b, b.value + b.factor * change);
        }
        for (const GeoNodeHandle::Binding& b : handle.bindings[std::size_t(secondAxis)]) {
            add(b, b.value + b.factor * second);
        }

        return !values->empty();
    }
    if (handle.turnsAboutAxes && (partKind(part) == kRotateKind)) {
        // The transform turns about the ring's axis through the origin, which for a transform
        // placed at pivot + translate leaves the translate as it is.
        std::array<double, 3> base;
        for (int i = 0; i < 3; ++i) {
            base[std::size_t(i)] = handle.bindings[std::size_t(3 + i)].front().value;
        }
        const GeoMatrix4 rotation = geoComposeTransform({ 0., 0., 0. }, base, { 1., 1., 1. }, { 0., 0., 0. }, handle.rotateOrder);
        const GeoMatrix4 turned = geoMatrixMultiply(aboutRotation(normalized(handle.rotateAxes[std::size_t(partAxis(part))]), change), rotation);
        const std::array<double, 3> angles = geoDecomposeRotation(turned, handle.rotateOrder, base);
        for (int i = 0; i < 3; ++i) {
            const GeoNodeHandle::Binding& b = handle.bindings[std::size_t(3 + i)].front();
            // Rounding leaves an angle the turn does not change a hair off, which is not written.
            if (std::abs(angles[std::size_t(i)] - b.value) > 1e-9) {
                add(b, angles[std::size_t(i)]);
            }
        }

        return !values->empty();
    }
    const bool scales = (partKind(part) == kScaleKind) || (part == GeoNodeHandle::kUniformScalePart);
    for (const GeoNodeHandle::Binding& b : handle.bindings[std::size_t(part)]) {
        if (scales) {
            add(b, b.value * std::pow(std::max(change, 0.001), b.factor));
        } else {
            add(b, b.value + b.factor * change);
        }
    }

    return !values->empty();
} // computeGeoHandleValues

bool
geoHandleTurnsFreely(const GeoNodeHandle& handle)
{
    if (!handle.turnsAboutAxes) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        const std::vector<GeoNodeHandle::Binding>& rotate = handle.bindings[std::size_t(3 + i)];
        if ((rotate.size() != 1) || (rotate.front().dimension != i) || (rotate.front().factor != 1.)) {
            return false;
        }
    }

    return true;
}

bool
geoHandleWorldValues(const GeoNodeHandle& handle,
                     bool pivotMode,
                     const GeoMatrix4& delta,
                     std::vector<GeoHandleKnobValue>* values)
{
    values->clear();
    const Vec3 translation { delta[3], delta[7], delta[11] };
    if (pivotMode) {
        return handle.hasPivot && pivotMoveValues(handle, translation, values);
    }
    const auto add = [values](const GeoNodeHandle::Binding& b, double value) {
        KnobDoublePtr knob = b.knob.lock();
        if (knob) {
            values->push_back(GeoHandleKnobValue { knob, b.dimension, value });
        }
    };
    GeoMatrix4 turn = delta;
    turn[3] = turn[7] = turn[11] = 0.;
    bool turns = false;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            turns = turns || (std::abs(turn[std::size_t(r * 4 + c)] - ((r == c) ? 1. : 0.)) > 1e-12);
        }
    }
    turns = turns && geoHandleTurnsFreely(handle);
    // Turning the angles turns about the frame's origin, so the origin goes where the delta takes
    // it however much the delta turns.
    const Vec3 moved = geoTransformPoint(turns ? delta : geoMatrixIdentity(), handle.origin);
    const Vec3 world = turns ? Vec3 { moved[0] - handle.origin[0], moved[1] - handle.origin[1], moved[2] - handle.origin[2] } : translation;
    // Column j of along is where a unit of translate part j moves the frame.
    std::array<double, 9> along;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            along[std::size_t(r * 3 + c)] = handle.bindings[std::size_t(c)].empty() ? ((r == c) ? 1. : 0.) : handle.axes[std::size_t(c)][std::size_t(r)];
        }
    }
    const std::optional<std::array<double, 9>> inverse = invert3(along);
    if (inverse) {
        for (int j = 0; j < 3; ++j) {
            const double amount = (*inverse)[std::size_t(j * 3)] * world[0] + (*inverse)[std::size_t(j * 3 + 1)] * world[1] + (*inverse)[std::size_t(j * 3 + 2)] * world[2];
            for (const GeoNodeHandle::Binding& b : handle.bindings[std::size_t(j)]) {
                add(b, b.value + b.factor * amount);
            }
        }
    }
    if (turns) {
        std::array<double, 3> base;
        for (int i = 0; i < 3; ++i) {
            base[std::size_t(i)] = handle.bindings[std::size_t(3 + i)].front().value;
        }
        const GeoMatrix4 rotation = geoComposeTransform({ 0., 0., 0. }, base, { 1., 1., 1. }, { 0., 0., 0. }, handle.rotateOrder);
        const std::array<double, 3> angles = geoDecomposeRotation(geoMatrixMultiply(turn, rotation), handle.rotateOrder, base);
        for (int i = 0; i < 3; ++i) {
            const GeoNodeHandle::Binding& b = handle.bindings[std::size_t(3 + i)].front();
            if (std::abs(angles[std::size_t(i)] - b.value) > 1e-9) {
                add(b, angles[std::size_t(i)]);
            }
        }
    }

    return !values->empty();
} // geoHandleWorldValues

bool
geoHandleRecentre(const GeoNodeHandle& handle,
                  const GeoNodeHandle::Vec3& origin,
                  GeoNodeHandle* recentred,
                  std::vector<GeoHandleKnobValue>* values)
{
    values->clear();
    if (!handle.hasPivot) {
        return false;
    }
    const Vec3 world { origin[0] - handle.origin[0], origin[1] - handle.origin[1], origin[2] - handle.origin[2] };
    if (!pivotMoveValues(handle, world, values)) {
        values->clear();

        return false;
    }
    *recentred = handle;
    const auto update = [values](GeoNodeHandle::Binding& b) {
        const KnobDoublePtr knob = b.knob.lock();
        for (const GeoHandleKnobValue& v : *values) {
            if ((v.knob == knob) && (v.dimension == b.dimension)) {
                b.value = v.value;
            }
        }
    };
    for (std::vector<GeoNodeHandle::Binding>& part : recentred->bindings) {
        for (GeoNodeHandle::Binding& b : part) {
            update(b);
        }
    }
    for (std::vector<GeoNodeHandle::Binding>& part : recentred->pivotTranslate) {
        for (GeoNodeHandle::Binding& b : part) {
            update(b);
        }
    }
    for (GeoNodeHandle::Binding& b : recentred->pivot) {
        update(b);
    }
    recentred->origin = origin;

    return true;
}

bool
geoHandleHasSpace(const GeoNodeHandle& handle)
{
    if (!handle.anyAxisRotate) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        const std::vector<GeoNodeHandle::Binding>& rotate = handle.bindings[std::size_t(3 + i)];
        if (handle.bindings[std::size_t(i)].empty() || (rotate.size() != 1) || (rotate.front().dimension != i) || (rotate.front().factor != 1.)) {
            return false;
        }
    }

    return true;
}

GeoNodeHandle
geoHandleInSpace(const GeoNodeHandle& handle,
                 GeoHandleSpaceEnum space)
{
    std::array<Vec3, 3> target;
    for (int i = 0; i < 3; ++i) {
        target[std::size_t(i)] = (space == eGeoHandleSpaceLocal) ? normalized(handle.scaleAxes[std::size_t(i)]) : unit(i);
    }

    return geoHandleInFrame(handle, target);
}

GeoNodeHandle
geoHandleInFrame(const GeoNodeHandle& handle,
                 const std::array<GeoNodeHandle::Vec3, 3>& target)
{
    if (!geoHandleHasSpace(handle)) {
        return handle;
    }
    // Column j of along is where a unit of translate part j moves the frame, so a move along a
    // target axis is along^-1 times it in units of the parts.
    std::array<double, 9> along;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            along[std::size_t(r * 3 + c)] = handle.axes[std::size_t(c)][std::size_t(r)];
        }
    }
    const std::optional<std::array<double, 9>> inverse = invert3(along);
    if (!inverse) {
        return handle;
    }
    GeoNodeHandle spaced = handle;
    for (int i = 0; i < 3; ++i) {
        if (spaced.pivotTranslate[std::size_t(i)].empty()) {
            spaced.pivotTranslate[std::size_t(i)] = handle.bindings[std::size_t(i)];
        }
    }
    for (int i = 0; i < 3; ++i) {
        const Vec3& axis = target[std::size_t(i)];
        std::vector<GeoNodeHandle::Binding> merged;
        for (int j = 0; j < 3; ++j) {
            const double amount = (*inverse)[std::size_t(j * 3)] * axis[0] + (*inverse)[std::size_t(j * 3 + 1)] * axis[1] + (*inverse)[std::size_t(j * 3 + 2)] * axis[2];
            for (const GeoNodeHandle::Binding& b : handle.bindings[std::size_t(j)]) {
                const KnobDoublePtr knob = b.knob.lock();
                const auto same = std::find_if(merged.begin(), merged.end(), [&knob, &b](const GeoNodeHandle::Binding& m) {
                    return (m.knob.lock() == knob) && (m.dimension == b.dimension);
                });
                if (same != merged.end()) {
                    same->factor += b.factor * amount;
                } else {
                    GeoNodeHandle::Binding scaled = b;
                    scaled.factor = b.factor * amount;
                    merged.push_back(scaled);
                }
            }
        }
        // A dimension the move leaves alone is not written, so no key is set on it.
        merged.erase(std::remove_if(merged.begin(), merged.end(), [](const GeoNodeHandle::Binding& m) {
                         return std::abs(m.factor) < 1e-12;
                     }),
                     merged.end());
        spaced.bindings[std::size_t(i)] = merged;
        spaced.axes[std::size_t(i)] = axis;
        spaced.rotateAxes[std::size_t(i)] = axis;
    }
    spaced.turnsAboutAxes = true;

    return spaced;
} // geoHandleInFrame

std::array<double, 3>
geoDecomposeRotation(const GeoMatrix4& rotation,
                     GeoRotateOrderEnum order,
                     const std::array<double, 3>& hint)
{
    static const int kAxes[6][3] = {
        { 0, 1, 2 },
        { 0, 2, 1 },
        { 1, 0, 2 },
        { 1, 2, 0 },
        { 2, 0, 1 },
        { 2, 1, 0 },
    };
    const int o = ((order >= eGeoRotateOrderXYZ) && (order <= eGeoRotateOrderZYX)) ? int(order) : 0;
    const int i = kAxes[o][0];
    const int j = kAxes[o][1];
    const int k = kAxes[o][2];
    // The rotation is Rk Rj Ri over column vectors; r(a, b) is its element at row a, column b.
    const auto r = [&rotation](int a, int b) {
        return rotation[std::size_t(a * 4 + b)];
    };
    // +1 when the order is a cyclic permutation of XYZ.
    const double s = ((j - i + 3) % 3 == 1) ? 1. : -1.;
    const double b = std::asin(std::min(1., std::max(-1., -s * r(k, i))));
    double a, c;
    if (std::abs(r(k, i)) < 1. - 1e-10) {
        a = std::atan2(s * r(k, j), r(k, k));
        c = std::atan2(s * r(j, i), r(i, i));
    } else {
        // Gimbal lock: only the sum or difference of the outer angles is defined.
        c = 0.;
        a = std::atan2(-s * r(j, k), r(j, j));
    }
    const double toDegrees = 180. / M_PI;
    // Two sets of angles give each rotation: (a, b, c) and (a + 180, 180 - b, c + 180).
    std::array<std::array<double, 3>, 2> candidates;
    candidates[0][std::size_t(i)] = a * toDegrees;
    candidates[0][std::size_t(j)] = b * toDegrees;
    candidates[0][std::size_t(k)] = c * toDegrees;
    candidates[1][std::size_t(i)] = a * toDegrees + 180.;
    candidates[1][std::size_t(j)] = 180. - b * toDegrees;
    candidates[1][std::size_t(k)] = c * toDegrees + 180.;
    std::array<double, 3> best = candidates[0];
    double bestDistance = -1.;
    for (std::array<double, 3>& candidate : candidates) {
        double distance = 0.;
        for (int axis = 0; axis < 3; ++axis) {
            double& angle = candidate[std::size_t(axis)];
            angle += 360. * std::round((hint[std::size_t(axis)] - angle) / 360.);
            distance += std::abs(angle - hint[std::size_t(axis)]);
        }
        if ((bestDistance < 0.) || (distance < bestDistance)) {
            best = candidate;
            bestDistance = distance;
        }
    }

    return best;
} // geoDecomposeRotation

GeoNodeHandle
makeGeoTransformHandle(const GeoTransformHandleKnobs& knobs,
                       double time,
                       GeoRotateOrderEnum order,
                       bool inverted)
{
    static const int kAxes[6][3] = {
        { 0, 1, 2 },
        { 0, 2, 1 },
        { 1, 0, 2 },
        { 1, 2, 0 },
        { 2, 0, 1 },
        { 2, 1, 0 },
    };
    GeoNodeHandle handle;
    if (!knobs.translate || !knobs.rotate || !knobs.scale) {
        return handle;
    }
    Vec3 translate, rotate, scale, pivot { 0., 0., 0. };
    const double uniform = knobs.uniformScale ? knobs.uniformScale->getValueAtTime(time, 0) : 1.;
    for (int i = 0; i < 3; ++i) {
        translate[std::size_t(i)] = knobs.translate->getValueAtTime(time, i);
        rotate[std::size_t(i)] = knobs.rotate->getValueAtTime(time, i);
        scale[std::size_t(i)] = knobs.scale->getValueAtTime(time, i) * uniform;
        if (knobs.pivot) {
            pivot[std::size_t(i)] = knobs.pivot->getValueAtTime(time, i);
        }
    }
    const int o = ((order >= eGeoRotateOrderXYZ) && (order <= eGeoRotateOrderZYX)) ? int(order) : 0;
    const GeoMatrix4 transform = geoComposeTransform(translate, rotate, scale, pivot, GeoRotateOrderEnum(o));
    const GeoMatrix4 rotation = geoComposeTransform({ 0., 0., 0. }, rotate, { 1., 1., 1. }, { 0., 0., 0. }, GeoRotateOrderEnum(o));

    // A ring turns about its axis as the rotations after it in the order carry it.
    std::array<Vec3, 3> turned;
    GeoMatrix4 after = geoMatrixIdentity();
    for (int i = 2; i >= 0; --i) {
        const int axis = kAxes[o][i];
        turned[std::size_t(axis)] = normalized(linearPart(after, unit(axis)));
        after = geoMatrixMultiply(after, axisRotation(axis, rotate[std::size_t(axis)]));
    }

    const double scaleFactor = inverted ? -1. : 1.;
    for (int i = 0; i < 3; ++i) {
        handle.bindings[std::size_t(i)].push_back(bind(knobs.translate, i, 1., time));
        handle.bindings[std::size_t(3 + i)].push_back(bind(knobs.rotate, i, 1., time));
        handle.bindings[std::size_t(6 + i)].push_back(bind(knobs.scale, i, scaleFactor, time));
    }
    if (knobs.uniformScale) {
        handle.bindings[GeoNodeHandle::kUniformScalePart].push_back(bind(knobs.uniformScale, 0, scaleFactor, time));
    } else {
        for (int i = 0; i < 3; ++i) {
            handle.bindings[GeoNodeHandle::kUniformScalePart].push_back(bind(knobs.scale, i, scaleFactor, time));
        }
    }

    if (!inverted) {
        handle.anyAxisRotate = true;
        handle.rotateOrder = GeoRotateOrderEnum(o);
        handle.origin = { pivot[0] + translate[0], pivot[1] + translate[1], pivot[2] + translate[2] };
        for (int i = 0; i < 3; ++i) {
            handle.axes[std::size_t(i)] = unit(i);
            handle.rotateAxes[std::size_t(i)] = turned[std::size_t(i)];
            handle.scaleAxes[std::size_t(i)] = normalized(linearPart(rotation, unit(i)));
        }
        if (knobs.pivot) {
            handle.hasPivot = true;
            for (int i = 0; i < 3; ++i) {
                handle.pivot[std::size_t(i)] = bind(knobs.pivot, i, 1., time);
                for (int j = 0; j < 3; ++j) {
                    handle.linear[std::size_t(i * 3 + j)] = transform[std::size_t(i * 4 + j)];
                }
            }
        }

        return handle;
    }

    // The inverse carries pivot + translate back to the pivot. A rotation of the transform turns
    // the geometry the other way about where the inverse carries its axis, which is exact when the
    // scale is uniform.
    const std::optional<GeoMatrix4> inverse = geoMatrixInverse(transform);
    handle.origin = pivot;
    for (int i = 0; i < 3; ++i) {
        const Vec3 along = inverse ? linearPart(*inverse, unit(i)) : unit(i);
        handle.axes[std::size_t(i)] = negated(along);
        const Vec3 about = inverse ? linearPart(*inverse, turned[std::size_t(i)]) : turned[std::size_t(i)];
        handle.rotateAxes[std::size_t(i)] = negated(normalized(about));
        handle.scaleAxes[std::size_t(i)] = unit(i);
    }

    return handle;
} // makeGeoTransformHandle

NATRON_NAMESPACE_EXIT
