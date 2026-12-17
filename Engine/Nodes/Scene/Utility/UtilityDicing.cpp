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

#include "UtilityDicing.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec4d.h>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
const int kMaxLevelLimit = 30;
const double kMinDepth = 1e-6;

// Clips the segment from a to b, in clip space, to the view volume's sides and to the front of the
// camera, which clip coordinates being linear along it allows. False when nothing is left, else the
// part left runs from *enter to *leave along it.
bool
clipSegment(const GfVec4d& a,
            const GfVec4d& b,
            double* enter,
            double* leave)
{
    const double fa[5] = { a[3] + a[0], a[3] - a[0], a[3] + a[1], a[3] - a[1], a[3] - kMinDepth };
    const double fb[5] = { b[3] + b[0], b[3] - b[0], b[3] + b[1], b[3] - b[1], b[3] - kMinDepth };

    *enter = 0.;
    *leave = 1.;
    for (int plane = 0; plane < 5; ++plane) {
        if (fa[plane] < 0. && fb[plane] < 0.) {
            return false;
        }
        if (fa[plane] < 0.) {
            *enter = std::max(*enter, fa[plane] / (fa[plane] - fb[plane]));
        } else if (fb[plane] < 0.) {
            *leave = std::min(*leave, fa[plane] / (fa[plane] - fb[plane]));
        }
    }

    return *enter <= *leave;
}

double
distanceToSegment(const GfVec3d& point,
                  const GfVec3d& a,
                  const GfVec3d& b)
{
    const GfVec3d ab = b - a;
    const double lengthSq = ab.GetLengthSq();
    const double t = lengthSq > 0. ? std::max(0., std::min(1., GfDot(point - a, ab) / lengthSq)) : 0.;

    return (a + t * ab - point).GetLength();
}

struct CameraSample {
    GfMatrix4d viewProjection;
    double pixelsPerUnit = 0.;
    // A perspective camera's position, which every point clip space puts at x = y = w = 0 shares.
    GfVec3d eye = GfVec3d(0.);
    bool hasEye = false;
};

GfVec4d
toClip(const GfVec3d& world,
       const GfMatrix4d& viewProjection)
{
    return GfVec4d(world[0], world[1], world[2], 1.) * viewProjection;
}

// The vertices of a face in order, each one the end its edge shares with the edge before it. False
// when the edges do not chain.
bool
faceVertices(const UtilityDicingTopology& topology,
             const VtVec2iArray& edgeVertices,
             std::size_t first,
             std::size_t count,
             std::vector<int>* vertices)
{
    vertices->clear();
    for (std::size_t k = 0; k < count; ++k) {
        const int previous = topology.faceEdges.cdata()[first + (k + count - 1) % count];
        const int edge = topology.faceEdges.cdata()[first + k];

        if (previous < 0 || edge < 0 || static_cast<std::size_t>(previous) >= edgeVertices.size() || static_cast<std::size_t>(edge) >= edgeVertices.size()) {
            return false;
        }

        const GfVec2i& a = edgeVertices.cdata()[previous];
        const GfVec2i& b = edgeVertices.cdata()[edge];

        if (b[0] == a[0] || b[0] == a[1]) {
            vertices->push_back(b[0]);
        } else if (b[1] == a[0] || b[1] == a[1]) {
            vertices->push_back(b[1]);
        } else {
            return false;
        }
    }

    return true;
}

// The nearest w of what is left of a polygon, in clip space, clipped to the view volume's sides and
// to the front of the camera; infinite when nothing is.
double
nearestInView(std::vector<GfVec4d> polygon)
{
    std::vector<GfVec4d> clipped;

    for (int plane = 0; plane < 5 && !polygon.empty(); ++plane) {
        const auto distance = [plane](const GfVec4d& c) {
            switch (plane) {
            case 0:
                return c[3] + c[0];
            case 1:
                return c[3] - c[0];
            case 2:
                return c[3] + c[1];
            case 3:
                return c[3] - c[1];
            default:
                return c[3] - kMinDepth;
            }
        };

        clipped.clear();
        for (std::size_t i = 0; i < polygon.size(); ++i) {
            const GfVec4d& a = polygon[i];
            const GfVec4d& b = polygon[(i + 1) % polygon.size()];
            const double da = distance(a);
            const double db = distance(b);

            if (da >= 0.) {
                clipped.push_back(a);
            }
            if ((da >= 0.) != (db >= 0.)) {
                clipped.push_back(a + (da / (da - db)) * (b - a));
            }
        }
        polygon.swap(clipped);
    }

    double nearest = std::numeric_limits<double>::infinity();

    for (const GfVec4d& c : polygon) {
        nearest = std::min(nearest, c[3]);
    }

    return nearest;
}

// Hands each edge the nearest depth in view of the diced faces beside it, so that a face filling the
// view with all its edges outside it is diced for how near it is, not as offscreen. An orthographic
// camera's depth is 1.
void
computeFaceDepths(const UtilityDicingTopology& topology,
                  const VtVec2iArray& edgeVertices,
                  const std::vector<GfVec4d>& clip,
                  bool orthographic,
                  std::vector<double>* faceDepth)
{
    const std::size_t faceCount = topology.faceSizes.size();
    const std::size_t faceEdgeCount = topology.faceEdges.size();
    const std::size_t edgeCount = edgeVertices.size();
    std::vector<int> vertices;
    std::vector<GfVec4d> polygon;
    std::size_t offset = 0;

    for (std::size_t face = 0; face < faceCount; ++face) {
        const int n = std::max(0, topology.faceSizes.cdata()[face]);
        const std::size_t first = offset;

        offset += static_cast<std::size_t>(n);
        if (n < 3 || !topology.diced[face] || offset > faceEdgeCount || !faceVertices(topology, edgeVertices, first, static_cast<std::size_t>(n), &vertices)) {
            continue;
        }
        polygon.clear();
        for (const int v : vertices) {
            if (v < 0 || static_cast<std::size_t>(v) >= clip.size()) {
                break;
            }
            polygon.push_back(clip[v]);
        }
        if (polygon.size() != vertices.size()) {
            continue;
        }

        const double nearest = nearestInView(polygon);

        if (!std::isfinite(nearest)) {
            continue;
        }

        const double depth = orthographic ? 1. : nearest;

        for (std::size_t k = first; k < offset; ++k) {
            const int edge = topology.faceEdges.cdata()[k];

            if (edge >= 0 && static_cast<std::size_t>(edge) < edgeCount) {
                (*faceDepth)[edge] = std::min((*faceDepth)[edge], depth);
            }
        }
    }
}
} // anon namespace

double
UtilityDicing::pixelsPerUnitBound(const GfRange3d& bounds,
                                  const GfMatrix4d& transform,
                                  const UtilityDicingCamera& camera,
                                  float offscreenScale)
{
    if (bounds.IsEmpty() || camera.width <= 0 || camera.height <= 0) {
        return 0.;
    }

    // The most the transform stretches a length is the square root of the largest eigenvalue of
    // M M^T, row vectors being transformed; power iteration from the longest row finds it.
    GfMatrix3d m;

    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            m[i][j] = transform[i][j];
        }
    }

    const GfMatrix3d gram = m * m.GetTranspose();
    GfVec3d v(1., 1., 1.);
    double stretchSq = 0.;

    for (int i = 0; i < 3; ++i) {
        const GfVec3d row(m[i][0], m[i][1], m[i][2]);

        if (row.GetLengthSq() > stretchSq) {
            stretchSq = row.GetLengthSq();
            v = GfVec3d(0.);
            v[i] = 1.;
        }
    }
    for (int iteration = 0; iteration < 32; ++iteration) {
        const GfVec3d next = v * gram;
        const double norm = next.GetLength();

        if (!(norm > 0.) || !std::isfinite(norm)) {
            break;
        }
        stretchSq = std::max(stretchSq, norm / v.GetLength());
        v = next / norm;
    }

    const double stretch = std::sqrt(stretchSq);
    const double offscreen = std::max(1., static_cast<double>(offscreenScale));
    GfVec3d corners[8];
    GfRange3d world;

    for (std::size_t c = 0; c < 8; ++c) {
        corners[c] = transform.Transform(bounds.GetCorner(c));
        world.UnionWith(corners[c]);
    }

    double most = 0.;

    for (const GfMatrix4d& viewProjection : camera.viewProjections) {
        const double ppuX = 0.5 * camera.width * GfVec3d(viewProjection[0][0], viewProjection[1][0], viewProjection[2][0]).GetLength();
        const double ppuY = 0.5 * camera.height * GfVec3d(viewProjection[0][1], viewProjection[1][1], viewProjection[2][1]).GetLength();
        const double pixelsPerUnit = std::max(ppuX, ppuY) * stretch;
        int outside[5] = { 0, 0, 0, 0, 0 };
        double nearestW = std::numeric_limits<double>::infinity();

        for (const GfVec3d& corner : corners) {
            const GfVec4d c = toClip(corner, viewProjection);

            outside[0] += c[0] > c[3];
            outside[1] += c[0] < -c[3];
            outside[2] += c[1] > c[3];
            outside[3] += c[1] < -c[3];
            outside[4] += c[3] <= kMinDepth;
            nearestW = std::min(nearestW, c[3]);
        }

        const bool inView = std::none_of(std::begin(outside), std::end(outside), [](int n) { return n == 8; });

        if (camera.orthographic) {
            most = std::max(most, inView ? pixelsPerUnit : pixelsPerUnit / offscreen);
            continue;
        }
        if (inView) {
            // w is linear, so its least over the box is at a corner, and no point in view of the box
            // is nearer than that.
            if (!(nearestW > kMinDepth)) {
                return std::numeric_limits<double>::infinity();
            }
            most = std::max(most, pixelsPerUnit / nearestW);
            continue;
        }

        // Offscreen edges are measured by their distance to the eye, which the box's bounds the least of.
        double distance = 0.;

        if (std::fabs(viewProjection.GetDeterminant()) > 0.) {
            const GfMatrix4d inverse = viewProjection.GetInverse();

            if (std::fabs(inverse[2][3]) > 0.) {
                const GfVec3d eye = GfVec3d(inverse[2][0], inverse[2][1], inverse[2][2]) / inverse[2][3];
                GfVec3d gap(0.);

                for (int i = 0; i < 3; ++i) {
                    gap[i] = std::max(0., std::max(world.GetMin()[i] - eye[i], eye[i] - world.GetMax()[i]));
                }
                distance = gap.GetLength();
            }
        }
        if (!(distance > kMinDepth)) {
            return std::numeric_limits<double>::infinity();
        }
        most = std::max(most, pixelsPerUnit / distance / offscreen);
    }

    return most;
}

int
UtilityDicing::quantize(double segments,
                        int maxLevel)
{
    maxLevel = std::max(0, std::min(maxLevel, kMaxLevelLimit));

    const int cap = 1 << maxLevel;

    if (!(segments > 1.)) {
        return 1;
    }
    if (segments >= static_cast<double>(cap)) {
        return cap;
    }

    int rate = 1;

    while (rate < segments) {
        rate *= 2;
    }

    return std::min(rate, cap);
}

std::vector<int>
UtilityDicing::edgeRates(const VtVec2iArray& edgeVertices,
                         const std::vector<UtilityDicingMeshSample>& samples,
                         const UtilityDicingCamera* camera,
                         const UtilityDicingSettings& settings,
                         const UtilityDicingTopology* topology)
{
    const std::size_t edgeCount = edgeVertices.size();
    std::vector<double> segments(edgeCount, 0.);
    const double length = static_cast<double>(settings.rate) * static_cast<double>(settings.multiplier);
    const bool pixel = settings.space == UtilityDicingSpace::Pixel && camera && !camera->viewProjections.empty() && camera->width > 0 && camera->height > 0;
    const double offscreen = std::max(1., static_cast<double>(settings.offscreenScale));
    std::vector<CameraSample> cameraSamples;

    if (pixel) {
        for (const GfMatrix4d& m : camera->viewProjections) {
            CameraSample sample;
            const double x = 0.5 * camera->width * GfVec3d(m[0][0], m[1][0], m[2][0]).GetLength();
            const double y = 0.5 * camera->height * GfVec3d(m[0][1], m[1][1], m[2][1]).GetLength();

            sample.viewProjection = m;
            sample.pixelsPerUnit = std::max(x, y);
            if (!camera->orthographic && std::fabs(m.GetDeterminant()) > 0.) {
                const GfMatrix4d inverse = m.GetInverse();
                const GfVec4d eye(inverse[2][0], inverse[2][1], inverse[2][2], inverse[2][3]);

                if (std::fabs(eye[3]) > 0. && std::isfinite(eye[3])) {
                    sample.eye = GfVec3d(eye[0], eye[1], eye[2]) / eye[3];
                    sample.hasEye = true;
                }
            }
            cameraSamples.push_back(sample);
        }
    }

    const bool byFace = pixel && topology && topology->faceSizes.size() <= topology->diced.size();
    std::vector<GfVec3d> world;
    std::vector<GfVec4d> clip;
    // Per edge, the distance to the nearest face beside it that is in view, infinite with none.
    std::vector<double> faceDepth;

    for (const UtilityDicingMeshSample& sample : samples) {
        const VtVec3fArray& points = sample.points;
        const std::size_t pointCount = points.size();
        const GfVec3f* p = points.cdata();
        const auto validEdge = [&](const GfVec2i& ends) {
            return ends[0] >= 0 && ends[1] >= 0 && static_cast<std::size_t>(ends[0]) < pointCount && static_cast<std::size_t>(ends[1]) < pointCount;
        };

        if (!pixel) {
            for (std::size_t e = 0; e < edgeCount; ++e) {
                const GfVec2i& ends = edgeVertices.cdata()[e];

                if (validEdge(ends)) {
                    segments[e] = std::max(segments[e], static_cast<double>((p[ends[1]] - p[ends[0]]).GetLength()) / length);
                }
            }
            continue;
        }

        world.resize(pointCount);
        for (std::size_t i = 0; i < pointCount; ++i) {
            world[i] = sample.transform.Transform(GfVec3d(p[i]));
        }
        for (const CameraSample& view : cameraSamples) {
            clip.resize(pointCount);
            for (std::size_t i = 0; i < pointCount; ++i) {
                clip[i] = toClip(world[i], view.viewProjection);
            }
            faceDepth.assign(byFace ? edgeCount : 0, std::numeric_limits<double>::infinity());
            if (byFace) {
                computeFaceDepths(*topology, edgeVertices, clip, camera->orthographic, &faceDepth);
            }
            for (std::size_t e = 0; e < edgeCount; ++e) {
                const GfVec2i& ends = edgeVertices.cdata()[e];

                if (!validEdge(ends)) {
                    continue;
                }

                const GfVec3d& a = world[ends[0]];
                const GfVec3d& b = world[ends[1]];
                const GfVec4d& ca = clip[ends[0]];
                const GfVec4d& cb = clip[ends[1]];
                double enter = 0.;
                double leave = 1.;
                const bool edgeInView = clipSegment(ca, cb, &enter, &leave);
                const bool faceInView = byFace && std::isfinite(faceDepth[e]);
                // The edge counts as if it faced the camera: one seen end-on still curves with the
                // surface along it, which only its full length can follow. In view, it is as near as
                // its nearest point in view; out of view its w can be anything down to zero beside the
                // camera, so its distance to the eye stands in.
                double depth = 1.;

                if (!camera->orthographic) {
                    if (edgeInView) {
                        depth = std::min(ca[3] + enter * (cb[3] - ca[3]), ca[3] + leave * (cb[3] - ca[3]));
                    } else if (view.hasEye) {
                        depth = distanceToSegment(view.eye, a, b);
                    } else {
                        depth = std::max(std::fabs(ca[3]), std::fabs(cb[3]));
                    }
                    if (faceInView) {
                        depth = std::min(depth, faceDepth[e]);
                    }
                    depth = std::max(kMinDepth, depth);
                }

                double edgeSegments = (b - a).GetLength() * view.pixelsPerUnit / depth / length;

                if (!edgeInView && !faceInView) {
                    edgeSegments /= offscreen;
                }
                segments[e] = std::max(segments[e], edgeSegments);
            }
        }
    }

    std::vector<int> rates(edgeCount);

    for (std::size_t e = 0; e < edgeCount; ++e) {
        rates[e] = quantize(segments[e], settings.maxLevel);
    }

    return rates;
}

std::size_t
UtilityDicing::estimateTriangles(const UtilityDicingTopology& topology,
                                 const std::vector<int>& edgeRates)
{
    const std::size_t faceCount = topology.faceSizes.size();
    const int* sizes = topology.faceSizes.cdata();
    const int* edges = topology.faceEdges.cdata();
    const std::size_t faceEdgeCount = topology.faceEdges.size();
    const auto rateOf = [&](std::size_t faceEdge) -> double {
        const int edge = faceEdge < faceEdgeCount ? edges[faceEdge] : -1;

        return edge >= 0 && static_cast<std::size_t>(edge) < edgeRates.size() ? std::max(1, edgeRates[edge]) : 1.;
    };
    double total = 0.;
    std::size_t offset = 0;

    for (std::size_t face = 0; face < faceCount; ++face) {
        const int n = sizes[face];
        const std::size_t first = offset;

        offset += static_cast<std::size_t>(std::max(0, n));
        if (n < 3 || face >= topology.diced.size() || !topology.diced[face]) {
            continue;
        }
        if (n == 4 && !topology.loop) {
            total += 2. * 0.5 * (rateOf(first) + rateOf(first + 2)) * 0.5 * (rateOf(first + 1) + rateOf(first + 3));
            continue;
        }

        double mean = 0.;

        for (int i = 0; i < n; ++i) {
            mean += rateOf(first + static_cast<std::size_t>(i));
        }
        mean /= n;
        total += topology.loop && n == 3 ? mean * mean : 0.5 * n * mean * mean;
    }

    return total >= static_cast<double>(std::numeric_limits<std::size_t>::max()) ? std::numeric_limits<std::size_t>::max() : static_cast<std::size_t>(total);
}

NATRON_NAMESPACE_EXIT
