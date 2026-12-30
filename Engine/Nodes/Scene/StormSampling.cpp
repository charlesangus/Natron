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

#include "StormSampling.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numeric>

NATRON_NAMESPACE_ENTER

namespace StormSampling {

namespace {
    double
    radicalInverse(int index,
                   int base)
    {
        double result = 0.;
        double scale = 1. / base;

        for (int i = index; i > 0; i /= base) {
            result += (i % base) * scale;
            scale /= base;
        }

        return result;
    }

    // Near the golden ratio of count, so consecutive jitters land on times far apart.
    int
    coprimeStride(int count)
    {
        int stride = std::max(1, (int)std::lround(count * 0.618));

        while (std::gcd(stride, count) != 1) {
            ++stride;
        }

        return stride;
    }
} // anon namespace

bool
closedShutter(double shutterOpen,
              double shutterClose)
{
    return !(shutterClose > shutterOpen);
}

std::vector<SubSample>
schedule(int samples,
         bool motionBlur,
         double shutterOpen,
         double shutterClose)
{
    const int count = std::max(samples, 1);
    std::vector<SubSample> result(count);

    if (count == 1) {
        return result;
    }
    const bool spread = motionBlur && !closedShutter(shutterOpen, shutterClose);
    std::vector<double> times(count, 0.);
    std::size_t nearest = 0;
    if (spread) {
        for (int i = 0; i < count; ++i) {
            times[i] = shutterOpen + (i + 0.5) / count * (shutterClose - shutterOpen);
            if (std::fabs(times[i]) < std::fabs(times[nearest])) {
                nearest = i;
            }
        }
    }
    const double representativeTime = times[nearest];
    times.erase(times.begin() + nearest);

    const int others = count - 1;
    const int stride = coprimeStride(others);
    for (int k = 0; k < others; ++k) {
        SubSample& s = result[k];
        // Index 0 of the sequence is the pixel's corner; the centre is the representative's.
        s.jitterX = radicalInverse(k + 1, 2) - 0.5;
        s.jitterY = radicalInverse(k + 1, 3) - 0.5;
        s.timeOffset = times[((std::size_t)k * stride) % others];
    }
    result.back().timeOffset = representativeTime;

    return result;
}

} // namespace StormSampling

NATRON_NAMESPACE_EXIT
