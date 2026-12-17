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
#include <limits>

#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec4d.h>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
const int kMaxLevelLimit = 30;
const double kMinDepth = 1e-6;

// Whether any part of the segment from a to b, in clip space, lies inside the view volume's sides
// and in front of the camera. Clip coordinates are linear along the segment, so it is clipped there.
bool
segmentInView(const GfVec4d& a,
              const GfVec4d& b)
{
    const double fa[5] = { a[3] + a[0], a[3] - a[0], a[3] + a[1], a[3] - a[1], a[3] - kMinDepth };
    const double fb[5] = { b[3] + b[0], b[3] - b[0], b[3] + b[1], b[3] - b[1], b[3] - kMinDepth };
    double enter = 0.;
    double leave = 1.;

    for (int plane = 0; plane < 5; ++plane) {
        if (fa[plane] < 0. && fb[plane] < 0.) {
            return false;
        }
        if (fa[plane] < 0.) {
            enter = std::max(enter, fa[plane] / (fa[plane] - fb[plane]));
        } else if (fb[plane] < 0.) {
            leave = std::min(leave, fa[plane] / (fa[plane] - fb[plane]));
        }
    }

    return enter <= leave;
}

struct CameraSample {
    GfMatrix4d viewProjection;
    double pixelsPerUnit = 0.;
};

GfVec4d
toClip(const GfVec3d& world,
       const GfMatrix4d& viewProjection)
{
    return GfVec4d(world[0], world[1], world[2], 1.) * viewProjection;
}
} // anon namespace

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
                         const UtilityDicingSettings& settings)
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
            cameraSamples.push_back(sample);
        }
    }

    for (const UtilityDicingMeshSample& sample : samples) {
        const VtVec3fArray& points = sample.points;
        const std::size_t pointCount = points.size();
        const GfVec3f* p = points.cdata();

        for (std::size_t e = 0; e < edgeCount; ++e) {
            const GfVec2i& ends = edgeVertices.cdata()[e];

            if (ends[0] < 0 || ends[1] < 0 || static_cast<std::size_t>(ends[0]) >= pointCount || static_cast<std::size_t>(ends[1]) >= pointCount) {
                continue;
            }
            if (!pixel) {
                segments[e] = std::max(segments[e], static_cast<double>((p[ends[1]] - p[ends[0]]).GetLength()) / length);
                continue;
            }

            const GfVec3d a = sample.transform.Transform(GfVec3d(p[ends[0]]));
            const GfVec3d b = sample.transform.Transform(GfVec3d(p[ends[1]]));
            const double worldLength = (b - a).GetLength();

            for (const CameraSample& view : cameraSamples) {
                const GfVec4d ca = toClip(a, view.viewProjection);
                const GfVec4d cb = toClip(b, view.viewProjection);
                // The edge counts as if it faced the camera: one seen end-on still curves with the
                // surface along it, which only its full length can follow.
                const double depth = camera->orthographic ? 1. : std::max(kMinDepth, std::fabs(0.5 * (ca[3] + cb[3])));
                double edgeSegments = worldLength * view.pixelsPerUnit / depth / length;

                if (!segmentInView(ca, cb)) {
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
