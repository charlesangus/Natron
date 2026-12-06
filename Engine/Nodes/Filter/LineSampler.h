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

#ifndef Engine_Nodes_Filter_LineSampler_h
#define Engine_Nodes_Filter_LineSampler_h

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>

NATRON_NAMESPACE_ENTER

/**
 * @brief The sampling of a segment shared by VectorBlur and EdgePushVector: equal steps along the
 * segment, each read with a bilinear tap. Kernels/linesampler.slang mirrors it in the same float
 * arithmetic, so that the CPU and the GPU sample the same points with the same weights.
 **/
namespace LineSampler {
/**
 * @brief The number of steps along a segment length pixels long: one a pixel, at least minSteps
 * and at most maxSteps.
 **/
inline int
steps(float length,
      int minSteps,
      int maxSteps)
{
    return std::min(maxSteps, std::max(minSteps, (int)std::ceil(length)));
}

/**
 * @brief The centre of step i of n, as a fraction of the segment in (0, 1).
 **/
inline float
stepPosition(int i,
             int n)
{
    return ((float)i + 0.5f) / (float)n;
}

/**
 * @brief A bilinear tap: the pixel (x0, y0) and its right, upper and upper-right neighbours,
 * weighted w00, w10, w01 and w11.
 **/
struct Bilinear {
    int x0 = 0;
    int y0 = 0;
    float w00 = 0.f;
    float w10 = 0.f;
    float w01 = 0.f;
    float w11 = 0.f;
};

/**
 * @brief The bilinear tap at the point (sx, sy) in pixel coordinates, pixel (x, y) being centred on
 * (x + 0.5, y + 0.5).
 **/
inline Bilinear
bilinear(float sx,
         float sy)
{
    const float gx = sx - 0.5f;
    const float gy = sy - 0.5f;
    const float x0f = std::floor(gx);
    const float y0f = std::floor(gy);
    const float ax = gx - x0f;
    const float ay = gy - y0f;
    Bilinear b;

    b.x0 = (int)x0f;
    b.y0 = (int)y0f;
    b.w00 = (1.f - ax) * (1.f - ay);
    b.w10 = ax * (1.f - ay);
    b.w01 = (1.f - ax) * ay;
    b.w11 = ax * ay;

    return b;
}
} // namespace LineSampler

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_LineSampler_h
