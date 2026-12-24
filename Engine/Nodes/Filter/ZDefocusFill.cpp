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

#include "ZDefocusFill.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

NATRON_NAMESPACE_ENTER

namespace {
int64_t
distance2(int x,
          int y,
          int32_t seed,
          int width)
{
    const int64_t dx = (int64_t)(seed % width) - x;
    const int64_t dy = (int64_t)(seed / width) - y;

    return dx * dx + dy * dy;
}
} // namespace

namespace ZDefocusFill {
std::vector<int>
floodSteps(double reach)
{
    int first = 1;

    // Bounded: a reach past half the int range is a blur no render can hold anyway.
    while ((2. * first - 1. < reach) && (first < (1 << 29))) {
        first *= 2;
    }
    std::vector<int> steps;
    for (int step = first; step >= 1; step /= 2) {
        steps.push_back(step);
    }

    return steps;
}

int
floodReach(const std::vector<int>& steps)
{
    int sum = 0;

    for (int step : steps) {
        sum += step;
    }

    return sum;
}

void
seedRow(const float* hole,
        const float* weight,
        int width,
        int height,
        int y,
        int32_t* seeds)
{
    seedRow(hole, weight, width, height, y, 0, width, seeds);
}

void
seedRow(const float* hole,
        const float* weight,
        int width,
        int height,
        int y,
        int x1,
        int x2,
        int32_t* seeds)
{
    for (int x = x1; x < x2; ++x) {
        const std::size_t i = (std::size_t)y * (std::size_t)width + (std::size_t)x;
        bool clear = weight[i] >= kSeedWeight;
        for (int dy = -1; clear && (dy <= 1); ++dy) {
            const int ny = y + dy;
            if ((ny < 0) || (ny >= height)) {
                continue;
            }
            for (int dx = -1; dx <= 1; ++dx) {
                const int nx = x + dx;
                if ((nx >= 0) && (nx < width) && (hole[(std::size_t)ny * (std::size_t)width + (std::size_t)nx] > kMinHole)) {
                    clear = false;
                    break;
                }
            }
        }
        seeds[i] = clear ? (int32_t)i : -1;
    }
}

void
floodRow(const int32_t* from,
         int width,
         int height,
         int y,
         int step,
         int32_t* to)
{
    floodRow(from, width, height, y, step, 0, width, to);
}

void
floodRow(const int32_t* from,
         int width,
         int height,
         int y,
         int step,
         int x1,
         int x2,
         int32_t* to)
{
    for (int x = x1; x < x2; ++x) {
        int32_t best = from[(std::size_t)y * (std::size_t)width + (std::size_t)x];
        int64_t bestDistance = (best >= 0) ? distance2(x, y, best, width) : INT64_MAX;
        for (int dy = -step; dy <= step; dy += step) {
            const int ny = y + dy;
            if ((ny < 0) || (ny >= height)) {
                continue;
            }
            for (int dx = -step; dx <= step; dx += step) {
                const int nx = x + dx;
                if ((nx < 0) || (nx >= width)) {
                    continue;
                }
                const int32_t seed = from[(std::size_t)ny * (std::size_t)width + (std::size_t)nx];
                if (seed < 0) {
                    continue;
                }
                const int64_t d = distance2(x, y, seed, width);
                if ((d < bestDistance) || ((d == bestDistance) && (seed < best))) {
                    best = seed;
                    bestDistance = d;
                }
            }
        }
        to[(std::size_t)y * (std::size_t)width + (std::size_t)x] = best;
    }
}

double
occlusionReach(double occluderRadius,
               double seedRadius)
{
    const double parallax = std::abs(occluderRadius - seedRadius);

    if (!(parallax >= kMinParallax)) {
        return -1.;
    }
    const double occluder = std::abs(occluderRadius);

    // A hidden point shows only within the difference of the two signed blurs of the edge that hides
    // it. Past the nearer blur's own width the nearer content is all but opaque, so a hidden pixel
    // further in than that width again changes nothing; behind a sharp occluder the fill would only
    // trade the average of what shows beside it for a copy of one pixel, so it fades out with the
    // nearer blur.
    return std::min(parallax, occluder + std::min(occluder, std::abs(seedRadius))) + std::min(occluder, kSlackPixels);
}

void
fillRow(const float* hole,
        const float* weight,
        const float* reach,
        const float* radius,
        const int32_t* nearest,
        int width,
        int y,
        int32_t* seed,
        float* scale)
{
    fillRow(hole, weight, reach, radius, nearest, width, y, 0, width, seed, scale);
}

void
fillRow(const float* hole,
        const float* weight,
        const float* reach,
        const float* radius,
        const int32_t* nearest,
        int width,
        int y,
        int x1,
        int x2,
        int32_t* seed,
        float* scale)
{
    for (int x = x1; x < x2; ++x) {
        const std::size_t i = (std::size_t)y * (std::size_t)width + (std::size_t)x;
        seed[i] = -1;
        scale[i] = 0.f;
        const float amount = std::min(hole[i], 1.f - weight[i]);
        const int32_t s = nearest[i];
        if ((amount <= kMinHole) || (s < 0) || !(weight[s] > 0.f)) {
            continue;
        }
        const double limit = occlusionReach(reach[i], radius[s]);
        if ((limit < 0.) || ((double)distance2(x, y, s, width) > limit * limit)) {
            continue;
        }
        seed[i] = s;
        scale[i] = amount / weight[s];
    }
}
} // namespace ZDefocusFill

NATRON_NAMESPACE_EXIT
