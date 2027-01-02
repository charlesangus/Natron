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

#include "ZDefocusEdgeSplit.h"

#include <algorithm>
#include <cmath>
#include <vector>

NATRON_NAMESPACE_ENTER

namespace {
// A split that leaves either sample this little of the pixel keeps it whole at the other depth.
const double kMinShare = 0.02;

int
clampTo(int v,
        int n)
{
    return std::clamp(v, 0, n - 1);
}

float
at(const float* grid,
   int width,
   int height,
   int x,
   int y)
{
    return grid[(std::size_t)clampTo(y, height) * (std::size_t)width + (std::size_t)clampTo(x, width)];
}

uint32_t
bitOf(int dx,
      int dy)
{
    return 1u << ((dy + 2) * 5 + (dx + 2));
}
} // namespace

namespace ZDefocusEdgeSplit {
void
range(const float* coc,
      int width,
      int height,
      int x,
      int y,
      float* lo,
      float* hi)
{
    *lo = at(coc, width, height, x, y);
    *hi = *lo;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const float c = at(coc, width, height, x + dx, y + dy);
            *lo = std::min(*lo, c);
            *hi = std::max(*hi, c);
        }
    }
}

bool
isEdge(float lo,
       float hi)
{
    return (double)hi - (double)lo > kThreshold;
}

float
snapped(float own,
        float lo,
        float hi)
{
    if (!isEdge(lo, hi)) {
        return own;
    }

    return ((double)own - (double)lo <= (double)hi - (double)own) ? lo : hi;
}

bool
candidate(const float* coc,
          const unsigned char* edge,
          int width,
          int height,
          int x,
          int y,
          float lo,
          float hi,
          ZDefocusEdgeCandidate* out)
{
    // In double: a circle at infinity is FLT_MAX, whose differences overflow a float.
    const double tol = 0.25 * ((double)hi - (double)lo);

    for (int pass = 0; pass < 2; ++pass) {
        const int reach = (pass == 0) ? 2 : 1;
        uint32_t front = 0;
        uint32_t back = 0;
        for (int dy = -reach; dy <= reach; ++dy) {
            for (int dx = -reach; dx <= reach; ++dx) {
                if ((dx == 0) && (dy == 0)) {
                    continue;
                }
                const int cx = clampTo(x + dx, width);
                const int cy = clampTo(y + dy, height);
                if ((cx != x + dx) || (cy != y + dy)) {
                    continue;
                }
                const std::size_t q = (std::size_t)cy * (std::size_t)width + (std::size_t)cx;
                // Edge neighbours are themselves mixtures, which would pull both means together.
                if ((pass == 0) && edge[q]) {
                    continue;
                }
                const double c = coc[q];
                if (std::abs(c - (double)lo) <= tol) {
                    front |= bitOf(dx, dy);
                } else if (std::abs((double)hi - c) <= tol) {
                    back |= bitOf(dx, dy);
                }
            }
        }
        if (front && back) {
            out->frontCoc = lo;
            out->backCoc = hi;
            out->frontMask = front;
            out->backMask = back;

            return true;
        }
    }

    return false;
}

float
neighbourMean(const float* plane,
              int width,
              int height,
              int x,
              int y,
              uint32_t mask)
{
    double sum = 0.;
    int n = 0;

    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            if (mask & bitOf(dx, dy)) {
                sum += at(plane, width, height, x + dx, y + dy);
                ++n;
            }
        }
    }

    return (n > 0) ? (float)(sum / n) : 0.f;
}

ZDefocusEdgeUnmix
unmix(const ZDefocusEdgeCandidate& candidate,
      const float* const* planes,
      int nPlanes,
      int width,
      int height,
      int x,
      int y)
{
    ZDefocusEdgeUnmix split;
    std::vector<double> front((std::size_t)nPlanes);
    std::vector<double> back((std::size_t)nPlanes);
    std::vector<double> own((std::size_t)nPlanes);
    double backMagnitude = 0.;

    for (int p = 0; p < nPlanes; ++p) {
        front[p] = neighbourMean(planes[p], width, height, x, y, candidate.frontMask);
        back[p] = neighbourMean(planes[p], width, height, x, y, candidate.backMask);
        own[p] = at(planes[p], width, height, x, y);
        if (!std::isfinite(front[p]) || !std::isfinite(back[p]) || !std::isfinite(own[p])) {
            return split;
        }
        backMagnitude = std::max(backMagnitude, std::abs(back[p]));
    }
    split.whole = false;
    // An element over nothing: its anti-aliased edge is all its own, at its depth.
    if (backMagnitude < 1e-5) {
        split.frontWeight = 1.f;

        return split;
    }
    double dd = 0.;
    double num = 0.;
    double magnitude = 1e-12;
    for (int p = 0; p < nPlanes; ++p) {
        const double d = front[p] - back[p];
        dd += d * d;
        num += (own[p] - back[p]) * d;
        magnitude += front[p] * front[p] + back[p] * back[p];
    }
    if (dd <= 1e-4 * magnitude) {
        split.whole = true;

        return split;
    }
    const double a = std::clamp(num / dd, 0., 1.);
    if (a > 1. - kMinShare) {
        split.frontWeight = 1.f;

        return split;
    }
    if (a < kMinShare) {
        split.backWeight = 1.f;

        return split;
    }
    double backMax = 0.;
    double ownMax = 0.;
    for (int p = 0; p < nPlanes; ++p) {
        const double f = a * front[p];
        const double b = own[p] - f;
        if (b < -1e-4 * (std::abs(own[p]) + 1e-3)) {
            split.proportional = true;
        }
        backMax = std::max(backMax, std::abs(split.proportional ? (1. - a) * own[p] : b));
        ownMax = std::max(ownMax, std::abs(own[p]));
    }
    split.frontWeight = (float)a;
    // Nothing left behind: the pixel is a partly covering front sample alone.
    if (!split.proportional && (backMax <= 1e-4 * ownMax)) {
        return split;
    }
    split.backWeight = (float)(1. - a);

    return split;
}

void
frontColour(const ZDefocusEdgeCandidate& candidate,
            const ZDefocusEdgeUnmix& split,
            const float* const* planes,
            int nPlanes,
            int width,
            int height,
            int x,
            int y,
            float* front)
{
    bool proportional = split.proportional;

    for (int p = 0; p < nPlanes; ++p) {
        const float own = at(planes[p], width, height, x, y);
        if (split.whole || (split.backWeight == 0.f)) {
            front[p] = own;
        } else if (split.frontWeight == 0.f) {
            front[p] = 0.f;
        } else {
            front[p] = split.frontWeight * neighbourMean(planes[p], width, height, x, y, candidate.frontMask);
            proportional = proportional || (own - front[p] < -1e-4f * (std::abs(own) + 1e-3f));
        }
    }
    if (!proportional || split.whole || (split.backWeight == 0.f) || (split.frontWeight == 0.f)) {
        return;
    }
    for (int p = 0; p < nPlanes; ++p) {
        front[p] = split.frontWeight * at(planes[p], width, height, x, y);
    }
}
} // namespace ZDefocusEdgeSplit

NATRON_NAMESPACE_EXIT
