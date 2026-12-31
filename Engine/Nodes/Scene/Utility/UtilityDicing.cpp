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
// part left runs from *enter to *leave along it. Each plane is moved outwards by its pad, if any.
bool
clipSegment(const GfVec4d& a,
            const GfVec4d& b,
            double* enter,
            double* leave,
            const double* pads = nullptr)
{
    double fa[5] = { a[3] + a[0], a[3] - a[0], a[3] + a[1], a[3] - a[1], a[3] - kMinDepth };
    double fb[5] = { b[3] + b[0], b[3] - b[0], b[3] + b[1], b[3] - b[1], b[3] - kMinDepth };

    if (pads) {
        for (int plane = 0; plane < 5; ++plane) {
            fa[plane] += pads[plane];
            fb[plane] += pads[plane];
        }
    }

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

// How far each of the view volume's five planes, in clip space, moves for a point moved by up to
// radius in world space: the plane's clip-space coefficients, as columns of viewProjection, bound the
// change. An infinite radius pads without limit.
void
planePads(const GfMatrix4d& viewProjection,
          double radius,
          double (&pads)[5])
{
    if (!(radius > 0.)) {
        std::fill(std::begin(pads), std::end(pads), 0.);
        return;
    }
    if (std::isinf(radius)) {
        std::fill(std::begin(pads), std::end(pads), radius);
        return;
    }

    const auto column = [&](int i) {
        return GfVec3d(viewProjection[0][i], viewProjection[1][i], viewProjection[2][i]);
    };
    const GfVec3d x = column(0);
    const GfVec3d y = column(1);
    const GfVec3d w = column(3);

    pads[0] = radius * (w + x).GetLength();
    pads[1] = radius * (w - x).GetLength();
    pads[2] = radius * (w + y).GetLength();
    pads[3] = radius * (w - y).GetLength();
    pads[4] = radius * w.GetLength();
}

bool
anyPad(const double (&pads)[5])
{
    return std::any_of(std::begin(pads), std::end(pads), [](double pad) { return pad > 0.; });
}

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
// to the front of the camera; infinite when nothing is. Both buffers are left holding anything.
double
nearestInView(std::vector<GfVec4d>& polygon,
              std::vector<GfVec4d>& clipped,
              const double* pads = nullptr)
{
    for (int plane = 0; plane < 5 && !polygon.empty(); ++plane) {
        const double pad = pads ? pads[plane] : 0.;
        const auto distance = [plane, pad](const GfVec4d& c) {
            switch (plane) {
            case 0:
                return c[3] + c[0] + pad;
            case 1:
                return c[3] - c[0] + pad;
            case 2:
                return c[3] + c[1] + pad;
            case 3:
                return c[3] - c[1] + pad;
            default:
                return c[3] - kMinDepth + pad;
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
// camera's depth is 1. A face outside the view that pads (when given) bring into it is measured at the
// nearest w of what the padded view holds of it.
void
computeFaceDepths(const UtilityDicingTopology& topology,
                  const VtVec2iArray& edgeVertices,
                  const std::vector<GfVec4d>& clip,
                  bool orthographic,
                  const double* pads,
                  std::vector<double>* faceDepth)
{
    const std::size_t faceCount = topology.faceSizes.size();
    const std::size_t faceEdgeCount = topology.faceEdges.size();
    const std::size_t edgeCount = edgeVertices.size();
    std::vector<int> vertices;
    std::vector<GfVec4d> polygon;
    std::vector<GfVec4d> clipped;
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

        double nearest = 0.;

        if (pads) {
            const std::vector<GfVec4d> whole = polygon;

            nearest = nearestInView(polygon, clipped);
            if (!std::isfinite(nearest)) {
                polygon = whole;
                nearest = std::max(kMinDepth, nearestInView(polygon, clipped, pads));
            }
        } else {
            nearest = nearestInView(polygon, clipped);
        }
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

// The square of the most the 3x3 part of transform stretches a length, or a little more: the largest
// eigenvalue of M M^T, row vectors being transformed, which M^T M shares. Neither matrix's largest
// absolute row sum (Gershgorin) nor its trace can be less than it, and the row sums are exact for the
// diagonal matrices a scale and a rotation make.
double
stretchSqBound(const GfMatrix4d& transform)
{
    double trace = 0.;
    double rowSums = 0.;
    double columnSums = 0.;

    for (int i = 0; i < 3; ++i) {
        const GfVec3d row(transform[i][0], transform[i][1], transform[i][2]);
        const GfVec3d column(transform[0][i], transform[1][i], transform[2][i]);
        double rowSum = 0.;
        double columnSum = 0.;

        for (int j = 0; j < 3; ++j) {
            rowSum += std::fabs(GfDot(row, GfVec3d(transform[j][0], transform[j][1], transform[j][2])));
            columnSum += std::fabs(GfDot(column, GfVec3d(transform[0][j], transform[1][j], transform[2][j])));
        }
        trace += row.GetLengthSq();
        rowSums = std::max(rowSums, rowSum);
        columnSums = std::max(columnSums, columnSum);
    }

    return std::min(trace, std::min(rowSums, columnSums));
}

// The nearest w of the part of a box left after clipping it to the view volume's sides and to the
// front of the camera; infinite when nothing is. clip holds its corners in clip space, in
// GfRange3d::GetCorner order, and toClip maps its own space to clip space. The least w over that convex
// part is at one of its vertices. Those on the box's faces are found by clipping the faces; the rest
// are corners of the view volume's front, at w = kMinDepth. Unless a face crosses that front, which
// clipping the faces finds, the front is wholly in the box or wholly out of it, as its centre is.
double
nearestOfBoxInView(const GfRange3d& bounds,
                   const GfVec4d (&clip)[8],
                   const GfMatrix4d& toClip,
                   std::vector<GfVec4d>& polygon,
                   std::vector<GfVec4d>& clipped)
{
    double nearest = std::numeric_limits<double>::infinity();

    for (int axis = 0; axis < 3; ++axis) {
        const int u = 1 << ((axis + 1) % 3);
        const int v = 1 << ((axis + 2) % 3);

        for (int side = 0; side < 2; ++side) {
            const int base = side << axis;

            polygon.assign({ clip[base], clip[base | u], clip[base | u | v], clip[base | v] });
            nearest = std::min(nearest, nearestInView(polygon, clipped));
        }
    }
    if (nearest <= kMinDepth) {
        return kMinDepth;
    }

    const GfMatrix3d columns(toClip[0][0], toClip[0][1], toClip[0][3],
                             toClip[1][0], toClip[1][1], toClip[1][3],
                             toClip[2][0], toClip[2][1], toClip[2][3]);
    double determinant = 0.;
    const GfMatrix3d inverse = columns.GetInverse(&determinant, 0.);

    if (determinant == 0.) {
        return std::isfinite(nearest) ? nearest : kMinDepth;
    }

    const GfVec3d onAxis = (GfVec3d(0., 0., kMinDepth) - GfVec3d(toClip[3][0], toClip[3][1], toClip[3][3])) * inverse;

    return bounds.Contains(onAxis) ? kMinDepth : nearest;
}
} // anon namespace

UtilityDicingView
UtilityDicingView::make(const GfMatrix4d& viewProjection,
                        const UtilityDicingCamera& camera)
{
    UtilityDicingView view;
    const double x = 0.5 * camera.width * GfVec3d(viewProjection[0][0], viewProjection[1][0], viewProjection[2][0]).GetLength();
    const double y = 0.5 * camera.height * GfVec3d(viewProjection[0][1], viewProjection[1][1], viewProjection[2][1]).GetLength();

    view.viewProjection = viewProjection;
    view.pixelsPerUnit = std::max(x, y);
    if (!camera.orthographic && std::fabs(viewProjection.GetDeterminant()) > 0.) {
        const GfMatrix4d inverse = viewProjection.GetInverse();
        const GfVec4d eye(inverse[2][0], inverse[2][1], inverse[2][2], inverse[2][3]);

        if (std::fabs(eye[3]) > 0. && std::isfinite(eye[3])) {
            view.eye = GfVec3d(eye[0], eye[1], eye[2]) / eye[3];
            view.hasEye = true;
        }
    }

    return view;
}

UtilityDicingBound::UtilityDicingBound(const UtilityDicingCamera& camera,
                                       float offscreenScale,
                                       float displacementBound)
    : _orthographic(camera.orthographic)
    , _offscreen(std::max(1., static_cast<double>(offscreenScale)))
    , _displacement(displacementBound > 0.f ? static_cast<double>(displacementBound) : 0.)
{
    if (camera.width <= 0 || camera.height <= 0) {
        return;
    }
    for (const GfMatrix4d& viewProjection : camera.viewProjections) {
        _views.push_back(UtilityDicingView::make(viewProjection, camera));
    }
}

double
UtilityDicingBound::operator()(const GfRange3d& bounds,
                               const GfMatrix4d& transform) const
{
    if (bounds.IsEmpty() || _views.empty()) {
        return 0.;
    }

    const double stretch = std::sqrt(stretchSqBound(transform));
    const double radius = std::isinf(_displacement) ? _displacement : _displacement * stretch;
    GfVec3d corners[8];
    GfRange3d world;

    for (std::size_t c = 0; c < 8; ++c) {
        corners[c] = transform.Transform(bounds.GetCorner(c));
        world.UnionWith(corners[c]);
    }

    double most = 0.;

    for (const UtilityDicingView& view : _views) {
        const double pixelsPerUnit = view.pixelsPerUnit * stretch;
        GfVec4d clip[8];
        int outside[5] = { 0, 0, 0, 0, 0 };
        int paddedOutside[5] = { 0, 0, 0, 0, 0 };
        double pads[5];
        double nearestW = std::numeric_limits<double>::infinity();

        planePads(view.viewProjection, radius, pads);
        for (int c = 0; c < 8; ++c) {
            clip[c] = toClip(corners[c], view.viewProjection);
            outside[0] += clip[c][0] > clip[c][3];
            outside[1] += clip[c][0] < -clip[c][3];
            outside[2] += clip[c][1] > clip[c][3];
            outside[3] += clip[c][1] < -clip[c][3];
            outside[4] += clip[c][3] <= kMinDepth;
            nearestW = std::min(nearestW, clip[c][3]);
            paddedOutside[0] += clip[c][0] - clip[c][3] > pads[1];
            paddedOutside[1] += -clip[c][0] - clip[c][3] > pads[0];
            paddedOutside[2] += clip[c][1] - clip[c][3] > pads[3];
            paddedOutside[3] += -clip[c][1] - clip[c][3] > pads[2];
            paddedOutside[4] += clip[c][3] <= kMinDepth - pads[4];
        }

        bool inView = std::none_of(std::begin(outside), std::end(outside), [](int n) { return n == 8; });
        const bool paddedInView = std::none_of(std::begin(paddedOutside), std::end(paddedOutside), [](int n) { return n == 8; });
        // An edge that displacement can lift into view is diced at the visible rate, or it would show faceted once lifted.
        const bool displacedIn = !inView && paddedInView;

        if (_orthographic) {
            most = std::max(most, inView || displacedIn ? pixelsPerUnit : pixelsPerUnit / _offscreen);
            continue;
        }
        // In front of the eye, w being linear, the least over the box is at a corner, and no point in
        // view of the box is nearer than that; a box reaching behind it has to be clipped.
        if (inView && outside[4] > 0) {
            std::vector<GfVec4d> polygon;
            std::vector<GfVec4d> clipped;

            nearestW = nearestOfBoxInView(bounds, clip, transform * view.viewProjection, polygon, clipped);
            inView = std::isfinite(nearestW);
        }
        if (inView) {
            most = std::max(most, pixelsPerUnit / std::max(kMinDepth, nearestW));
        }

        // Offscreen edges are measured by their distance to the eye, which the box's bounds the least
        // of. Those of a box partly in view count too: they can pass nearer the eye than what is seen.
        double distance = 0.;

        if (view.hasEye) {
            GfVec3d gap(0.);

            for (int i = 0; i < 3; ++i) {
                gap[i] = std::max(0., std::max(world.GetMin()[i] - view.eye[i], view.eye[i] - world.GetMax()[i]));
            }
            distance = gap.GetLength();
        }
        most = std::max(most, pixelsPerUnit / std::max(kMinDepth, distance) / (displacedIn ? 1. : _offscreen));
    }

    return most;
}

double
UtilityDicing::pixelsPerUnitBound(const GfRange3d& bounds,
                                  const GfMatrix4d& transform,
                                  const UtilityDicingCamera& camera,
                                  float offscreenScale,
                                  float displacementBound)
{
    return UtilityDicingBound(camera, offscreenScale, displacementBound)(bounds, transform);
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
    std::vector<UtilityDicingView> cameraSamples;

    if (pixel) {
        for (const GfMatrix4d& m : camera->viewProjections) {
            cameraSamples.push_back(UtilityDicingView::make(m, *camera));
        }
    }

    const bool byFace = pixel && topology && topology->faceSizes.size() <= topology->diced.size();
    std::vector<GfVec3d> world;
    std::vector<GfVec4d> clip;
    // Per edge, the distance to the nearest face beside it that is in view, infinite with none.
    std::vector<double> faceDepth;
    const double displacement = settings.displacementBound > 0.f ? static_cast<double>(settings.displacementBound) : 0.;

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
        const double radius = std::isinf(displacement) ? displacement : displacement * std::sqrt(stretchSqBound(sample.transform));

        for (const UtilityDicingView& view : cameraSamples) {
            double pads[5];

            planePads(view.viewProjection, radius, pads);

            const bool padded = anyPad(pads);

            clip.resize(pointCount);
            for (std::size_t i = 0; i < pointCount; ++i) {
                clip[i] = toClip(world[i], view.viewProjection);
            }
            faceDepth.assign(byFace ? edgeCount : 0, std::numeric_limits<double>::infinity());
            if (byFace) {
                computeFaceDepths(*topology, edgeVertices, clip, camera->orthographic, padded ? pads : nullptr, &faceDepth);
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
                double paddedEnter = 0.;
                double paddedLeave = 1.;
                const bool edgeDisplacedIn = padded && !edgeInView && clipSegment(ca, cb, &paddedEnter, &paddedLeave, pads);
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

                if (!edgeInView && !edgeDisplacedIn && !faceInView) {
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
