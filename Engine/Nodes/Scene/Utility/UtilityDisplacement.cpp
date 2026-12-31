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

#include "UtilityDisplacement.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <utility>
#include <vector>

#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4f.h>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

const std::size_t kUtilityDisplacementBatch = 1 << 14;

namespace {
struct PollHook {
    std::mutex mutex;
    std::function<void()> hook;
    std::atomic<bool> set { false };
};

PollHook&
pollHook()
{
    static PollHook hook;

    return hook;
}

bool
haltedAt(std::size_t i,
         const UtilityDisplacementStopCheck& stopped)
{
    if (i == 0 || i % kUtilityDisplacementBatch != 0) {
        return false;
    }

    PollHook& poll = pollHook();

    if (poll.set.load(std::memory_order_acquire)) {
        std::function<void()> hook;

        {
            const std::lock_guard<std::mutex> l(poll.mutex);

            hook = poll.hook;
        }
        if (hook) {
            hook();
        }
    }

    return stopped && stopped();
}

float
finiteOrZero(float v)
{
    return std::isfinite(v) ? v : 0.f;
}

bool
validTriangle(const GfVec3i& triangle,
              std::size_t pointCount)
{
    for (int corner = 0; corner < 3; ++corner) {
        if (triangle[corner] < 0 || static_cast<std::size_t>(triangle[corner]) >= pointCount) {
            return false;
        }
    }

    return true;
}

bool
stFits(const UtilityDisplacementSt& st,
       std::size_t pointCount,
       std::size_t triangleCount)
{
    switch (st.binding) {
    case UtilityScene::eColorBindingConstant:
        return !st.values.empty();
    case UtilityScene::eColorBindingTriangle:
        return st.values.size() >= triangleCount;
    case UtilityScene::eColorBindingVertex:
        return st.values.size() >= pointCount;
    case UtilityScene::eColorBindingCorner:
        return st.values.size() >= triangleCount * 3;
    }

    return false;
}

const GfVec2f&
stAt(const UtilityDisplacementSt& st,
     std::size_t triangle,
     int corner,
     int point)
{
    switch (st.binding) {
    case UtilityScene::eColorBindingConstant:
        return st.values.cdata()[0];
    case UtilityScene::eColorBindingTriangle:
        return st.values.cdata()[triangle];
    case UtilityScene::eColorBindingCorner:
        return st.values.cdata()[3 * triangle + corner];
    case UtilityScene::eColorBindingVertex:
    default:
        return st.values.cdata()[point];
    }
}

float
sampleAmount(const UtilityDisplacementSource& source,
             const GfVec2f& st,
             float footprint)
{
    return finiteOrZero(utilitySampleTexture(*source.texture, source.asset, utilityTransformSt(*source.texture, st), footprint)[0]);
}

GfVec3d
faceNormal(const GfVec3f& p0,
           const GfVec3f& p1,
           const GfVec3f& p2)
{
    return GfCross(GfVec3d(p1 - p0), GfVec3d(p2 - p0));
}

// Which way the triangles wind against the given normals, from the unmoved surface so that a displacement folding
// the surface over can't turn it: -1 when their face normals mostly point against them, 1 otherwise.
bool
orientation(const VtVec3fArray& points,
            const VtVec3fArray& normals,
            const VtVec3iArray& triangles,
            const UtilityDisplacementStopCheck& stopped,
            double* sign)
{
    const std::size_t pointCount = points.size();
    const bool hasNormals = normals.size() == pointCount;
    double agreement = 0.;

    *sign = 1.;
    if (!hasNormals) {
        return true;
    }
    for (std::size_t t = 0; t < triangles.size(); ++t) {
        if (haltedAt(t, stopped)) {
            return false;
        }

        const GfVec3i& triangle = triangles.cdata()[t];

        if (!validTriangle(triangle, pointCount)) {
            continue;
        }

        const GfVec3d face = faceNormal(points.cdata()[triangle[0]], points.cdata()[triangle[1]], points.cdata()[triangle[2]]);
        const GfVec3d along(normals.cdata()[triangle[0]] + normals.cdata()[triangle[1]] + normals.cdata()[triangle[2]]);
        const double d = GfDot(face, along);

        if (std::isfinite(d)) {
            agreement += d;
        }
    }
    *sign = agreement < 0. ? -1. : 1.;

    return true;
}

// The area-weighted unit normals of points' triangles, times sign; a point whose triangles have no area takes its
// fallback normal, or none without one.
bool
areaNormals(const VtVec3fArray& points,
            const VtVec3iArray& triangles,
            const VtVec3fArray& fallback,
            double sign,
            const UtilityDisplacementStopCheck& stopped,
            VtVec3fArray* out)
{
    const std::size_t pointCount = points.size();
    std::vector<GfVec3d> sums(pointCount, GfVec3d(0.));

    for (std::size_t t = 0; t < triangles.size(); ++t) {
        if (haltedAt(t, stopped)) {
            return false;
        }

        const GfVec3i& triangle = triangles.cdata()[t];

        if (!validTriangle(triangle, pointCount)) {
            continue;
        }

        // The cross product's length is twice the area, which is the weight.
        const GfVec3d face = faceNormal(points.cdata()[triangle[0]], points.cdata()[triangle[1]], points.cdata()[triangle[2]]);

        if (!std::isfinite(face[0]) || !std::isfinite(face[1]) || !std::isfinite(face[2])) {
            continue;
        }
        for (int corner = 0; corner < 3; ++corner) {
            sums[triangle[corner]] += face;
        }
    }

    VtVec3fArray normals(pointCount);
    GfVec3f* dst = normals.data();

    for (std::size_t p = 0; p < pointCount; ++p) {
        if (haltedAt(p, stopped)) {
            return false;
        }

        const double length = sums[p].GetLength();

        if (length > 0. && std::isfinite(length)) {
            dst[p] = GfVec3f(sums[p] * (sign / length));
        } else {
            dst[p] = p < fallback.size() ? fallback.cdata()[p] : GfVec3f(0.f);
        }
    }
    out->swap(normals);

    return true;
}

bool
displaceWithSign(const VtVec3fArray& points,
                 const VtVec3fArray& normals,
                 const VtVec3iArray& triangles,
                 const VtFloatArray& amounts,
                 double sign,
                 const UtilityDisplacementStopCheck& stopped,
                 VtVec3fArray* displacedPoints,
                 VtVec3fArray* displacedNormals)
{
    const std::size_t pointCount = points.size();
    const std::size_t movable = std::min(pointCount, std::min(normals.size(), amounts.size()));
    VtVec3fArray moved = points;
    GfVec3f* dst = moved.data();

    for (std::size_t p = 0; p < movable; ++p) {
        if (haltedAt(p, stopped)) {
            return false;
        }
        dst[p] += normals.cdata()[p] * amounts.cdata()[p];
    }

    VtVec3fArray movedNormals;

    if (!areaNormals(moved, triangles, normals, sign, stopped, &movedNormals)) {
        return false;
    }
    displacedPoints->swap(moved);
    displacedNormals->swap(movedNormals);

    return true;
}
} // anon namespace

void
utilitySetDisplacementPollHookForTests(std::function<void()> hook)
{
    PollHook& poll = pollHook();
    const std::lock_guard<std::mutex> l(poll.mutex);

    poll.set.store(static_cast<bool>(hook), std::memory_order_release);
    poll.hook = std::move(hook);
}

UtilityDisplacementSource
UtilityDisplacementSource::fromMaterial(const UtilityMaterialDesc& material,
                                        const UtilityTextureAsset* asset)
{
    UtilityDisplacementSource source;

    // What the renderer shades as unsupported it does not displace either, so the geometry never moves by data
    // it has said it cannot read, such as a texture on a second coordinate set.
    if (material.kind != UtilityMaterialDesc::eKindPreviewSurface) {
        return source;
    }
    source.constant = material.displacement;
    if (material.displacementTexture) {
        source.texture = &*material.displacementTexture;
        source.asset = asset;
    }

    return source;
}

float
utilityDisplacementBound(const UtilityDisplacementSource& source)
{
    if (!source.texture) {
        return std::abs(finiteOrZero(source.constant));
    }

    const float bound = utilityTextureOutputBound(*source.texture, source.asset)[0];

    return std::isnan(bound) ? 0.f : std::abs(bound);
}

bool
utilityDisplacementAmounts(std::size_t pointCount,
                           const VtVec3iArray& triangles,
                           const UtilityDisplacementSt& st,
                           const UtilityDisplacementSource& source,
                           const UtilityDisplacementStopCheck& stopped,
                           VtFloatArray* amounts)
{
    const std::size_t triangleCount = triangles.size();

    if (!source.texture) {
        VtFloatArray constant(pointCount, finiteOrZero(source.constant));

        amounts->swap(constant);

        return true;
    }
    if (!stFits(st, pointCount, triangleCount)) {
        // Any coordinates do: with no asset the texture reads its fallback.
        const float fallback = finiteOrZero(utilitySampleTexture(*source.texture, nullptr, GfVec2f(0.f), kUtilityFinestLevel)[0]);
        VtFloatArray constant(pointCount, fallback);

        amounts->swap(constant);

        return true;
    }

    std::vector<float> longest(pointCount, 0.f);

    for (std::size_t t = 0; t < triangleCount; ++t) {
        if (haltedAt(t, stopped)) {
            return false;
        }

        const GfVec3i& triangle = triangles.cdata()[t];

        if (!validTriangle(triangle, pointCount)) {
            continue;
        }

        const GfVec2f corners[3] = { stAt(st, t, 0, triangle[0]), stAt(st, t, 1, triangle[1]), stAt(st, t, 2, triangle[2]) };

        for (int corner = 0; corner < 3; ++corner) {
            const GfVec2f& here = corners[corner];
            float& edge = longest[triangle[corner]];

            for (int other = 1; other < 3; ++other) {
                const float length = (corners[(corner + other) % 3] - here).GetLength();

                if (std::isfinite(length)) {
                    edge = std::max(edge, length);
                }
            }
        }
    }

    const float transformFootprint = utilityTransformFootprint(*source.texture);
    const auto footprintOf = [&](std::size_t point) {
        const float edge = longest[point];

        return edge > 0.f ? std::log2(edge) + transformFootprint : kUtilityFinestLevel;
    };
    VtFloatArray result(pointCount, 0.f);
    float* out = result.data();

    if (st.binding == UtilityScene::eColorBindingVertex) {
        for (std::size_t p = 0; p < pointCount; ++p) {
            if (haltedAt(p, stopped)) {
                return false;
            }
            out[p] = sampleAmount(source, st.values.cdata()[p], footprintOf(p));
        }
        amounts->swap(result);

        return true;
    }

    std::vector<double> sums(pointCount, 0.);
    std::vector<unsigned> reads(pointCount, 0u);

    for (std::size_t t = 0; t < triangleCount; ++t) {
        if (haltedAt(t, stopped)) {
            return false;
        }

        const GfVec3i& triangle = triangles.cdata()[t];

        if (!validTriangle(triangle, pointCount)) {
            continue;
        }
        for (int corner = 0; corner < 3; ++corner) {
            const int point = triangle[corner];

            sums[point] += sampleAmount(source, stAt(st, t, corner, point), footprintOf(point));
            ++reads[point];
        }
    }
    for (std::size_t p = 0; p < pointCount; ++p) {
        if (haltedAt(p, stopped)) {
            return false;
        }
        out[p] = reads[p] > 0 ? static_cast<float>(sums[p] / reads[p]) : 0.f;
    }
    amounts->swap(result);

    return true;
}

bool
utilityDisplacePoints(const VtVec3fArray& points,
                      const VtVec3fArray& normals,
                      const VtVec3iArray& triangles,
                      const VtFloatArray& amounts,
                      const UtilityDisplacementStopCheck& stopped,
                      VtVec3fArray* displacedPoints,
                      VtVec3fArray* displacedNormals)
{
    double sign = 1.;

    if (!orientation(points, normals, triangles, stopped, &sign)) {
        return false;
    }

    return displaceWithSign(points, normals, triangles, amounts, sign, stopped, displacedPoints, displacedNormals);
}

bool
utilityDisplace(const VtVec3fArray& points,
                const VtVec3fArray& normals,
                const std::shared_ptr<const UtilityScene::PointMotion>& motion,
                const VtVec3iArray& triangles,
                const UtilityDisplacementSt& st,
                const UtilityDisplacementSource& source,
                const UtilityDisplacementStopCheck& stopped,
                UtilityDisplaced* displaced)
{
    UtilityDisplaced result;
    VtFloatArray amounts;
    double frameSign = 1.;

    if (!utilityDisplacementAmounts(points.size(), triangles, st, source, stopped, &amounts)
        || !orientation(points, normals, triangles, stopped, &frameSign)
        || !displaceWithSign(points, normals, triangles, amounts, frameSign, stopped, &result.points, &result.normals)) {
        return false;
    }
    if (motion) {
        const std::shared_ptr<UtilityScene::PointMotion> moved = std::make_shared<UtilityScene::PointMotion>();

        moved->times = motion->times;
        moved->radii = motion->radii;
        for (std::size_t s = 0; s < motion->points.size(); ++s) {
            const VtVec3fArray& stepPoints = motion->points[s];
            VtVec3fArray stepNormals;
            double stepSign = frameSign;

            if (s < motion->normals.size() && motion->normals[s].size() == stepPoints.size()) {
                stepNormals = motion->normals[s];
                if (!orientation(stepPoints, stepNormals, triangles, stopped, &stepSign)) {
                    return false;
                }
            } else if (!areaNormals(stepPoints, triangles, VtVec3fArray(), frameSign, stopped, &stepNormals)) {
                return false;
            }

            VtVec3fArray movedPoints;
            VtVec3fArray movedNormals;

            if (!displaceWithSign(stepPoints, stepNormals, triangles, amounts, stepSign, stopped, &movedPoints, &movedNormals)) {
                return false;
            }
            moved->points.push_back(movedPoints);
            moved->normals.push_back(movedNormals);
        }
        result.motion = moved;
    }
    result.bound = utilityDisplacementBound(source);
    *displaced = result;

    return true;
}

NATRON_NAMESPACE_EXIT
