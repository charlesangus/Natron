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

#ifndef Engine_Nodes_Filter_EdgeClampMath_h
#define Engine_Nodes_Filter_EdgeClampMath_h

#include <algorithm>
#include <cmath>
#include <cstddef>

// The per-line arithmetic of EdgeClamp's smoothing, with no dependence on the rest of the engine so
// that it can be checked on its own. Kernels/edgeclamp.slang performs the same operations in the
// same order.
namespace EdgeClampMath {

// exp(-4.5): the Gaussian's value at its cut-off, three standard deviations out.
const float kGaussianTail = 0.011108996538242306f;

// The smoothing bounded by the extent's diagonal, the farthest a pixel lies from any seed. A larger
// smoothing never changes min(smoothing, distance); bounding it first keeps the tap count within
// an int however large the knob is set.
inline float
boundedSmoothing(double smoothing,
                 int width,
                 int height)
{
    return (float)std::min(smoothing, std::hypot((double)width, (double)height));
}

// The smoothing radius of a pixel at distance from its seed: min(smoothing, distance) / sqrt(2),
// so that the blur of the rows then the columns spreads about as far as the distance itself.
inline float
smoothingRadius(float smoothing,
                float distance)
{
    return std::min(smoothing, distance) / 1.41421356f;
}

// The largest tap offset of a blur of radius r: the taps are the offsets k with |k| < r, so that a
// radius at or below 1 leaves the pixel as it is.
inline int
smoothingTaps(float r)
{
    return (r > 1.f) ? ((int)std::ceil(r) - 1) : 0;
}

// The weight of tap k of a blur of radius r: a Gaussian of standard deviation r / 3 less its value
// at r, so that it falls to 0 at the radius and the blur changes continuously with it.
inline float
smoothingWeight(int k,
                float r)
{
    const float q = (float)k / r;
    const float a = -4.5f * q;
    const float e = std::exp(a * q);

    return e - kGaussianTail;
}

// Sample j of each of the three lines of n values, in[0..2], stride floats apart, blurred by radius
// r: the weighted mean of the taps within the line, summed from the lowest offset up, into out[0..2].
inline void
smoothSample(const float* const in[3],
             std::size_t stride,
             int n,
             int j,
             float r,
             float out[3])
{
    const int taps = smoothingTaps(r);

    if (taps == 0) {
        for (int c = 0; c < 3; ++c) {
            out[c] = in[c][(std::size_t)j * stride];
        }

        return;
    }
    const int first = std::max(j - taps, 0);
    const int last = std::min(j + taps, n - 1);
    float sum[3] = { 0.f, 0.f, 0.f };
    float total = 0.f;
    for (int i = first; i <= last; ++i) {
        const float w = smoothingWeight(i - j, r);
        for (int c = 0; c < 3; ++c) {
            sum[c] += w * in[c][(std::size_t)i * stride];
        }
        total += w;
    }
    for (int c = 0; c < 3; ++c) {
        out[c] = sum[c] / total;
    }
}

} // namespace EdgeClampMath

#endif // Engine_Nodes_Filter_EdgeClampMath_h
