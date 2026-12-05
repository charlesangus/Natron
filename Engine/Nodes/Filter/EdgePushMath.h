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

#ifndef Engine_Nodes_Filter_EdgePushMath_h
#define Engine_Nodes_Filter_EdgePushMath_h

#include <cstddef>
#include <cstdint>

// The per-line arithmetic of EdgePush's fill, with no dependence on the rest of the engine so that
// it can be checked on its own. Kernels/edgepush.slang performs the same operations in the same
// order, one thread a line.
namespace EdgePushMath {

// A pixel with no seed.
const uint32_t kNoSeed = 0xFFFFFFFFu;

// The nearest seed of every pixel of one column of `height` pixels, within that column: nearestY[y]
// is the y of the seed nearest to y, the lower one when two are equally near, or -1 with none.
// isSeed(y) says whether the pixel at y is a seed; flags is scratch for `height` values.
template <typename IsSeed>
void
nearestInColumn(int height,
                IsSeed isSeed,
                int* nearestY,
                char* flags)
{
    int last = -1;
    for (int y = 0; y < height; ++y) {
        flags[y] = isSeed(y) ? 1 : 0;
        if (flags[y]) {
            last = y;
        }
        nearestY[y] = last;
    }
    int next = -1;
    for (int y = height - 1; y >= 0; --y) {
        if (flags[y]) {
            next = y;
        }
        const int lower = nearestY[y];
        if (lower < 0) {
            nearestY[y] = next;
        } else if ((next >= 0) && ((next - y) < (y - lower))) {
            nearestY[y] = next;
        }
    }
}

// floor(a / b) for b > 0.
inline int64_t
floorDiv(int64_t a,
         int64_t b)
{
    const int64_t q = a / b;

    return ((a % b) < 0) ? (q - 1) : q;
}

// The exact nearest seed of every pixel of the row at y, `width` pixels wide, given columnY[x], the y
// of the nearest seed within column x or -1: out[x] is the seed's index y * width + x, the nearest
// of all by Euclidean distance, the lowest index among equally near ones, or kNoSeed. stackX and
// stackStart are scratch for `width` values each.
//
// Each column offers one candidate, whose squared distance to x is a parabola in x. The candidates
// are taken left to right and kept as the lower envelope: for a pair, the later candidate is
// nearer from some x on, and from there on only, so that the first x where it is nearer, the
// distance and then the index deciding a tie, is an exact integer.
inline void
nearestInRow(int width,
             int y,
             const int* columnY,
             int* stackX,
             int* stackStart,
             uint32_t* out)
{
    int n = 0;
    for (int q = 0; q < width; ++q) {
        const int ys = columnY[q];
        if (ys < 0) {
            continue;
        }
        const int64_t gq = (int64_t)ys - y;
        const int64_t aq = (int64_t)q * q + gq * gq;
        for (;;) {
            if (n == 0) {
                stackX[0] = q;
                stackStart[0] = 0;
                n = 1;
                break;
            }
            const int v = stackX[n - 1];
            const int yv = columnY[v];
            const int64_t gv = (int64_t)yv - y;
            const int64_t av = (int64_t)v * v + gv * gv;
            const int64_t d = aq - av;
            const int64_t c = 2 * ((int64_t)q - v);
            const int64_t fl = floorDiv(d, c);
            const bool equalAtFloor = (d - fl * c) == 0;
            const int64_t first = (equalAtFloor && (ys < yv)) ? fl : (fl + 1);
            if (first <= stackStart[n - 1]) {
                --n;
                continue;
            }
            if (first < width) {
                stackX[n] = q;
                stackStart[n] = (int)first;
                ++n;
            }
            break;
        }
    }
    int k = 0;
    for (int x = 0; x < width; ++x) {
        if (n == 0) {
            out[x] = kNoSeed;
            continue;
        }
        while ((k + 1 < n) && (stackStart[k + 1] <= x)) {
            ++k;
        }
        out[x] = (uint32_t)((int64_t)columnY[stackX[k]] * width + stackX[k]);
    }
}

// A running total of floats kept to far more than float precision: the total so far is hi + lo,
// to about 2^-70 of itself. A window's sum is the difference of two totals, (hi - hi') + (lo - lo'),
// accurate to float epsilon of the window and not of the line's total, however long the line.
struct CompensatedTotal {
    float hi = 0.f;
    float lo = 0.f;
};

class CompensatedSum {
public:
    // Adds x and returns the total, each operation rounded to float and in this order. The first
    // two steps are full TwoSums, which are exact whatever the magnitudes. The last, which folds
    // the low part into the high one, is a FastTwoSum: exact only while the high part's magnitude
    // is at least the low part's, as it is once a line's total has grown past the values added, so a
    // total that cancels to near zero can lose a little below float epsilon of the line's largest
    // total.
    CompensatedTotal add(float x)
    {
        const float t = _hi + x;
        const float bx = t - _hi;
        const float e = (_hi - (t - bx)) + (x - bx);
        const float l = _lo + e;
        const float bl = l - _lo;
        const float e2 = (_lo - (l - bl)) + (e - bl);
        _carry = _carry + e2;
        const float h = t + l;
        const float r = l - (h - t);
        _hi = h;
        _lo = r;

        CompensatedTotal total;
        total.hi = _hi;
        total.lo = _lo + _carry;

        return total;
    }

private:
    float _hi = 0.f;
    float _lo = 0.f;
    float _carry = 0.f;
};

// The sum of the values between the totals `below` (before the window) and `upto` (its last value).
inline float
windowSum(const CompensatedTotal& upto,
          const CompensatedTotal& below)
{
    const float hi = upto.hi - below.hi;
    const float lo = upto.lo - below.lo;

    return hi + lo;
}

} // namespace EdgePushMath

#endif // Engine_Nodes_Filter_EdgePushMath_h
