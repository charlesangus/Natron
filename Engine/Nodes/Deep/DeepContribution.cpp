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

#include "DeepContribution.h"

#include <algorithm>
#include <cmath>

NATRON_NAMESPACE_ENTER

namespace DeepContribution {
double
clampAlpha(double a)
{
    return (a < 0.) ? 0. : ((a > 1.) ? 1. : a);
}

namespace {
    // The share of a homogeneous volumetric sample's contribution lying between the fractions f0 and
    // f1 of its depth range: (1 - a)^f0 - (1 - a)^f1 over a, tending to f1 - f0 as a tends to 0. An
    // opaque sample's whole contribution is in its front piece, since nothing behind it shows.
    double
    volumeShare(double a,
                double f0,
                double f1)
    {
        if (a <= 0.) {
            return f1 - f0;
        }
        if (a >= 1.) {
            return (f0 <= 0.) ? 1. : 0.;
        }
        const double l = std::log1p(-a);

        return (std::exp(f0 * l) - std::exp(f1 * l)) / a;
    }

    // The alpha of the part of a homogeneous volumetric sample of alpha a spanning the fraction f of
    // its depth range.
    float
    pieceDensity(double a,
                 double f)
    {
        if (a <= 0.) {
            return 0.f;
        }
        if (a >= 1.) {
            return 1.f;
        }

        return (float)-std::expm1(f * std::log1p(-a));
    }

    bool
    allValuesZero(const float* rec,
                  int numValues)
    {
        for (int v = 0; v < numValues; ++v) {
            if (rec[kRecValues + v] != 0.f) {
                return false;
            }
        }

        return true;
    }
} // namespace

std::size_t
mergeCoincident(const std::vector<float>& gather,
                int numValues,
                int alphaIndex,
                Scratch& s,
                std::vector<float>* merged)
{
    const int stride = kRecValues + numValues;
    const std::size_t n = gather.size() / stride;

    merged->clear();
    if (n == 0) {
        return 0;
    }

    const float* src = gather.data();
    bool anyVolume = false;
    for (std::size_t i = 0; i < n; ++i) {
        if (src[(i * stride) + kRecZBack] > src[(i * stride) + kRecZ]) {
            anyVolume = true;
            break;
        }
    }

    const float* frag = src;
    std::size_t numFrag = n;
    if (anyVolume) {
        s.boundaries.clear();
        for (std::size_t i = 0; i < n; ++i) {
            s.boundaries.push_back(src[(i * stride) + kRecZ]);
            s.boundaries.push_back(src[(i * stride) + kRecZBack]);
        }
        std::sort(s.boundaries.begin(), s.boundaries.end());
        s.boundaries.erase(std::unique(s.boundaries.begin(), s.boundaries.end()), s.boundaries.end());

        s.fragments.clear();
        for (std::size_t i = 0; i < n; ++i) {
            const float* rec = src + (i * stride);
            const float z = rec[kRecZ];
            const float zback = rec[kRecZBack];
            if (zback <= z) {
                const std::size_t at = s.fragments.size();
                s.fragments.insert(s.fragments.end(), rec, rec + stride);
                s.fragments[at + kRecZBack] = z;
                continue;
            }
            const double a = clampAlpha(rec[kRecDensity]);
            const double extent = (double)zback - (double)z;
            std::vector<float>::const_iterator cut = std::upper_bound(s.boundaries.begin(), s.boundaries.end(), z);
            float front = z;
            for (;;) {
                const float back = ((cut != s.boundaries.end()) && (*cut < zback)) ? *cut : zback;
                const double f0 = ((double)front - z) / extent;
                const double f1 = ((double)back - z) / extent;
                const float share = (float)volumeShare(a, f0, f1);
                const std::size_t at = s.fragments.size();
                s.fragments.resize(at + stride);
                float* piece = s.fragments.data() + at;
                piece[kRecZ] = front;
                piece[kRecZBack] = back;
                piece[kRecDensity] = pieceDensity(a, f1 - f0);
                for (int v = 0; v < numValues; ++v) {
                    piece[kRecValues + v] = rec[kRecValues + v] * share;
                }
                if (back >= zback) {
                    break;
                }
                front = back;
                ++cut;
            }
        }
        frag = s.fragments.data();
        numFrag = s.fragments.size() / stride;
    } else if (n > 1) {
        s.fragments.assign(src, src + (n * stride));
        for (std::size_t i = 0; i < n; ++i) {
            s.fragments[(i * stride) + kRecZBack] = s.fragments[(i * stride) + kRecZ];
        }
        frag = s.fragments.data();
    }

    s.order.resize(numFrag);
    for (std::size_t i = 0; i < numFrag; ++i) {
        s.order[i] = (int)i;
    }
    std::sort(s.order.begin(), s.order.end(), [frag, stride](int a, int b) {
        const float* ra = frag + ((std::size_t)a * stride);
        const float* rb = frag + ((std::size_t)b * stride);
        if (ra[kRecZ] != rb[kRecZ]) {
            return ra[kRecZ] < rb[kRecZ];
        }

        return ra[kRecZBack] < rb[kRecZBack];
    });

    for (std::size_t i = 0; i < numFrag;) {
        const float* first = frag + ((std::size_t)s.order[i] * stride);
        const std::size_t at = merged->size();
        merged->insert(merged->end(), first, first + stride);
        float* dst = merged->data() + at;
        if (dst[kRecZBack] < dst[kRecZ]) {
            dst[kRecZBack] = dst[kRecZ];
        }
        double densityWeighted = (double)first[kRecDensity] * first[kRecValues + alphaIndex];
        double alphaSum = first[kRecValues + alphaIndex];
        float densityMax = first[kRecDensity];
        std::size_t j = i + 1;
        for (; j < numFrag; ++j) {
            const float* rec = frag + ((std::size_t)s.order[j] * stride);
            if ((rec[kRecZ] != first[kRecZ]) || (rec[kRecZBack] != first[kRecZBack])) {
                break;
            }
            for (int v = 0; v < numValues; ++v) {
                dst[kRecValues + v] += rec[kRecValues + v];
            }
            densityWeighted += (double)rec[kRecDensity] * rec[kRecValues + alphaIndex];
            alphaSum += rec[kRecValues + alphaIndex];
            densityMax = std::max(densityMax, rec[kRecDensity]);
        }
        dst[kRecDensity] = (alphaSum > 0.) ? (float)(densityWeighted / alphaSum) : densityMax;
        if (allValuesZero(dst, numValues)) {
            merged->resize(at);
        }
        i = j;
    }

    return merged->size() / stride;
} // mergeCoincident
} // namespace DeepContribution

NATRON_NAMESPACE_EXIT
