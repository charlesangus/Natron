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

#include "GeoAttribPaintBrush.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
constexpr std::size_t kAbortStride = 65536;

double
lerp(double a,
     double b,
     double t)
{
    return a + (b - a) * t;
}

// 1 within radius * (1 - softEdge), smoothstepping to 0 at radius, 0 beyond.
double
falloff(double distance,
        double radius,
        double softEdge)
{
    if (!(distance <= radius)) {
        return 0.;
    }
    const double inner = radius * (1. - std::clamp(softEdge, 0., 1.));
    if ((distance <= inner) || !(radius > inner)) {
        return 1.;
    }
    const double t = (distance - inner) / (radius - inner);

    return 1. - t * t * (3. - 2. * t);
}

double
distance(const std::array<double, 3>& a,
         const std::array<double, 3>& b)
{
    const double dx = a[0] - b[0];
    const double dy = a[1] - b[1];
    const double dz = a[2] - b[2];

    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

GfVec3d
toVec(const std::array<double, 3>& a)
{
    return GfVec3d(a[0], a[1], a[2]);
}

std::array<double, 3>
toArray(const GfVec3d& v)
{
    return { v[0], v[1], v[2] };
}

void
clearHit(GeoPaintSample* sample)
{
    sample->hasHit = false;
    sample->hitPosition = { 0., 0., 0. };
    sample->hitNormal = { 0., 0., 0. };
    sample->primitive = -1;
    sample->primitiveVertexCount = 0;
    sample->primitiveTriangle = 0;
    sample->barycentrics = { 0., 0., 0. };
    sample->point = -1;
    sample->hasUv = false;
    sample->uv = { 0., 0. };
}

// The triangle a sample's hit names on mesh, -1 for none.
std::int64_t
hitTriangle(const GeoPaintMesh& mesh,
            const GeoPaintSample& sample)
{
    if (!sample.hasHit || (sample.primitive < 0) || ((std::size_t)sample.primitive >= mesh.primitiveVertexCount.size()) || (mesh.primitiveVertexCount[(std::size_t)sample.primitive] != sample.primitiveVertexCount)) {
        return -1;
    }

    return mesh.triangleOf(sample.primitive, sample.primitiveTriangle);
}
} // anonymous namespace

GeoPaintSample
geoPaintMirrorSample(const GeoPaintStroke& stroke,
                     const GeoPaintSample& sample)
{
    const GfVec3d direction = toVec(stroke.mirrorDirection);
    const double length = direction.GetLength();
    if (!(length > 0.) || !std::isfinite(length)) {
        return sample;
    }
    const GfVec3d n = direction / length;
    const GfVec3d origin = toVec(stroke.mirrorOrigin);
    auto reflect = [&n](const GfVec3d& v) {
        return v - 2. * GfDot(v, n) * n;
    };
    auto reflectPoint = [&n, &origin](const GfVec3d& p) {
        return p - 2. * GfDot(p - origin, n) * n;
    };

    GeoPaintSample out = sample;
    // The rows are the camera's x, y and z axes and its position; negating the reflected x axis
    // keeps the frame right-handed, which flips the view left to right.
    double* m = out.camera.cameraToWorld;
    const GfVec3d x = -reflect(GfVec3d(m[0], m[1], m[2]));
    const GfVec3d y = reflect(GfVec3d(m[4], m[5], m[6]));
    const GfVec3d z = reflect(GfVec3d(m[8], m[9], m[10]));
    const GfVec3d t = reflectPoint(GfVec3d(m[12], m[13], m[14]));
    for (int k = 0; k < 3; ++k) {
        m[k] = x[k];
        m[4 + k] = y[k];
        m[8 + k] = z[k];
        m[12 + k] = t[k];
    }
    out.u = 1. - sample.u;
    const bool hasHit = sample.hasHit;
    const std::array<double, 3> position = toArray(reflectPoint(toVec(sample.hitPosition)));
    const std::array<double, 3> normal = toArray(reflect(toVec(sample.hitNormal)));
    clearHit(&out);
    out.hasHit = hasHit;
    if (hasHit) {
        out.hitPosition = position;
        out.hitNormal = normal;
    }

    return out;
}

bool
geoPaintHitFallback(const GeoDetail& detail,
                    const GeoPaintMesh& mesh,
                    const SceneRaster::ExplicitCamera& camera,
                    double u,
                    double v,
                    double spraySize,
                    GeoPaintSample* sample)
{
    clearHit(sample);
    GfFrustum frustum;
    if ((sample->viewWidth <= 0) || (sample->viewHeight <= 0) || !(spraySize >= 0.) || !geoPaintFrustum(camera, &frustum)) {
        return false;
    }
    const GeoPaintProjector projector(frustum);
    GeoIndex best = -1;
    double bestDistance = spraySize;
    for (GeoIndex i = 0; i < mesh.pointCount(); ++i) {
        const std::array<double, 3> p = detail.pointPosition(mesh.pointOffsets[(std::size_t)i]);
        double pu, pv;
        if (!projector.project(toVec(p), &pu, &pv)) {
            continue;
        }
        const double d = std::hypot((pu - u) * sample->viewWidth, (pv - v) * sample->viewHeight);
        if ((d < bestDistance) || ((best < 0) && (d <= bestDistance))) {
            best = i;
            bestDistance = d;
        }
    }
    if (best < 0) {
        return false;
    }
    const GfVec3f& normal = mesh.pointNormals[(std::size_t)best];
    sample->hasHit = true;
    sample->point = best;
    sample->hitPosition = detail.pointPosition(mesh.pointOffsets[(std::size_t)best]);
    sample->hitNormal = { (double)normal[0], (double)normal[1], (double)normal[2] };

    return true;
}

void
geoPaintStencil(const GeoDetail& detail,
                const GeoPaintMesh& mesh,
                const GeoPaintStroke& stroke,
                const GeoPaintSample& recorded,
                const GeoElementMask& paintable,
                bool mirrored,
                std::vector<float>* weights,
                const std::function<bool()>& aborted)
{
    const GeoIndex pointCount = mesh.pointCount();
    if (weights->size() < (std::size_t)pointCount) {
        weights->resize((std::size_t)pointCount, 0.f);
    }
    auto isAborted = [&aborted]() {
        return aborted && aborted();
    };

    const GeoPaintSample sample = mirrored ? geoPaintMirrorSample(stroke, recorded) : recorded;
    const double pressure = sample.pressure;
    const double scale = std::max(0., lerp(1., pressure, stroke.radiusPressure));
    const double radius = stroke.radius * scale;
    const double spray = stroke.spraySize * scale;
    const double strength = stroke.opacity * lerp(1., pressure, stroke.opacityPressure);
    if (!(strength > 0.) || (pointCount == 0)) {
        return;
    }
    const bool hasHit = sample.hasHit;
    if (!hasHit && (stroke.shape != eGeoPaintShapeScreen) && (stroke.shape != eGeoPaintShapeFill)) {
        return;
    }

    auto position = [&detail, &mesh](GeoIndex point) {
        return detail.pointPosition(mesh.pointOffsets[(std::size_t)point]);
    };
    auto isPaintable = [&paintable, &mesh](GeoIndex point) {
        if (paintable.empty()) {
            return true;
        }
        const std::size_t offset = (std::size_t)mesh.pointOffsets[(std::size_t)point];

        return (offset < paintable.size()) && (paintable[offset] != 0);
    };

    // The hit's triangle (none on a mirrored pass, whose hit names no primitive) and the hit's
    // point: the triangle corner nearest the hit, the point hit, or the point nearest the hit.
    const std::int64_t triangle = hitTriangle(mesh, sample);
    GeoIndex seed = -1;
    if (hasHit) {
        if (triangle >= 0) {
            double nearest = std::numeric_limits<double>::infinity();
            for (GeoIndex corner : mesh.cornerPoints[(std::size_t)triangle]) {
                const double d = distance(position(corner), sample.hitPosition);
                if (d < nearest) {
                    nearest = d;
                    seed = corner;
                }
            }
        } else if ((sample.point >= 0) && (sample.point < pointCount)) {
            seed = sample.point;
        } else if (mesh.points) {
            seed = mesh.points->nearest(sample.hitPosition);
        }
    }
    if (stroke.connectedOnly && (seed < 0)) {
        return;
    }
    const std::int32_t piece = (seed >= 0) ? mesh.pieceOf(seed) : -1;

    // Candidates with their falloff.
    std::vector<std::pair<GeoIndex, double>> candidates;
    switch (stroke.shape) {
    case eGeoPaintShapeVolume:
    case eGeoPaintShapeSurface: {
        if (!mesh.points) {
            break;
        }
        if ((stroke.shape == eGeoPaintShapeVolume) || (triangle < 0 && sample.point >= 0) || (seed < 0)) {
            std::vector<GeoIndex> within;
            mesh.points->within(sample.hitPosition, radius, 0, within);
            for (GeoIndex p : within) {
                candidates.emplace_back(p, falloff(distance(position(p), sample.hitPosition), radius, stroke.softEdge));
            }
            break;
        }
        // Flood over polygon edges through points within the radius.
        std::vector<char> visited((std::size_t)pointCount, 0);
        std::vector<GeoIndex> queue;
        if (triangle >= 0) {
            for (GeoIndex corner : mesh.cornerPoints[(std::size_t)triangle]) {
                queue.push_back(corner);
            }
        } else {
            queue.push_back(seed);
        }
        for (GeoIndex p : queue) {
            visited[(std::size_t)p] = 1;
        }
        for (std::size_t head = 0; head < queue.size(); ++head) {
            if (((head % kAbortStride) == 0) && isAborted()) {
                return;
            }
            const GeoIndex p = queue[head];
            const double d = distance(position(p), sample.hitPosition);
            if (!(d <= radius)) {
                continue;
            }
            candidates.emplace_back(p, falloff(d, radius, stroke.softEdge));
            for (GeoIndex n : mesh.pointNeighbours[(std::size_t)p]) {
                if (!visited[(std::size_t)n]) {
                    visited[(std::size_t)n] = 1;
                    queue.push_back(n);
                }
            }
        }
        break;
    }
    case eGeoPaintShapeScreen: {
        GfFrustum frustum;
        if ((sample.viewWidth <= 0) || (sample.viewHeight <= 0) || !geoPaintFrustum(sample.camera, &frustum)) {
            break;
        }
        const GeoPaintProjector projector(frustum);
        for (GeoIndex p = 0; p < pointCount; ++p) {
            if (((p % (GeoIndex)kAbortStride) == 0) && isAborted()) {
                return;
            }
            double pu, pv;
            if (!projector.project(toVec(position(p)), &pu, &pv)) {
                continue;
            }
            const double d = std::hypot((pu - sample.u) * sample.viewWidth, (pv - sample.v) * sample.viewHeight);
            if (d <= spray) {
                candidates.emplace_back(p, falloff(d, spray, stroke.softEdge));
            }
        }
        break;
    }
    case eGeoPaintShapeFill:
        candidates.reserve((std::size_t)pointCount);
        for (GeoIndex p = 0; p < pointCount; ++p) {
            candidates.emplace_back(p, 1.);
        }
        break;
    case eGeoPaintShapeNearestPoint:
        if (seed >= 0) {
            candidates.emplace_back(seed, 1.);
        }
        break;
    }

    // Restrictions.
    std::vector<std::pair<GeoIndex, double>> kept;
    kept.reserve(candidates.size());
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (((i % kAbortStride) == 0) && isAborted()) {
            return;
        }
        const GeoIndex p = candidates[i].first;
        if ((candidates[i].second > 0.) && isPaintable(p) && (!stroke.connectedOnly || (mesh.pieceOf(p) == piece))) {
            kept.push_back(candidates[i]);
        }
    }
    const bool frontFaceOnly = stroke.frontFaceOnly && (stroke.shape != eGeoPaintShapeSurface);
    if (frontFaceOnly || stroke.visibleOnly) {
        GfFrustum frustum;
        if (!geoPaintFrustum(sample.camera, &frustum)) {
            return;
        }
        if (frontFaceOnly) {
            const GeoPaintProjector projector(frustum);
            double reference = 1.;
            if (hasHit) {
                const double facing = GfDot(toVec(sample.hitNormal), projector.towardCamera(toVec(sample.hitPosition)));
                reference = (facing < 0.) ? -1. : 1.;
            }
            std::vector<std::pair<GeoIndex, double>> facing;
            facing.reserve(kept.size());
            for (const auto& c : kept) {
                const GfVec3d normal(mesh.pointNormals[(std::size_t)c.first]);
                if (GfDot(normal, projector.towardCamera(toVec(position(c.first)))) * reference >= 0.) {
                    facing.push_back(c);
                }
            }
            kept.swap(facing);
        }
        if (stroke.visibleOnly && !kept.empty()) {
            if (!mesh.index) {
                return;
            }
            std::vector<GfVec3f> points(kept.size());
            for (std::size_t i = 0; i < kept.size(); ++i) {
                const std::array<double, 3> p = position(kept[i].first);
                points[i] = GfVec3f((float)p[0], (float)p[1], (float)p[2]);
            }
            std::vector<std::uint8_t> visible(kept.size(), 0);
            mesh.index->visible(points.data(), nullptr, points.size(), frustum, stroke.visibilityBias, visible.data());
            std::vector<std::pair<GeoIndex, double>> seen;
            seen.reserve(kept.size());
            for (std::size_t i = 0; i < kept.size(); ++i) {
                if (visible[i]) {
                    seen.push_back(kept[i]);
                }
            }
            kept.swap(seen);
        }
    }

    for (const auto& c : kept) {
        float& w = (*weights)[(std::size_t)c.first];
        w = std::max(w, (float)(strength * c.second));
    }
} // geoPaintStencil

NATRON_NAMESPACE_EXIT
