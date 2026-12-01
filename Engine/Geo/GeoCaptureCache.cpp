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

#include "GeoCaptureCache.h"

#include <algorithm>
#include <bit>
#include <cmath>

NATRON_NAMESPACE_ENTER

namespace {
U64
mix(U64 x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;

    return x ^ (x >> 31);
}
} // anonymous namespace

double
geoCaptureKernel(GeoCaptureKernelEnum kernel,
                 double t)
{
    t = std::abs(t);
    if (!(t < 1.)) {
        return 0.;
    }
    const double t2 = t * t;
    switch (kernel) {
    case eGeoCaptureKernelElendt: {
        const double u = 1. - t2;

        return u * u;
    }
    case eGeoCaptureKernelBlinn: {
        constexpr double k = 4.;
        const double floor = std::exp(-k);

        return (std::exp(-k * t2) - floor) / (1. - floor);
    }
    case eGeoCaptureKernelLinks:
        if (t < 1. / 3.) {
            return 1. - 3. * t2;
        }

        return 1.5 * (1. - t) * (1. - t);
    case eGeoCaptureKernelRenderMan:
        return 1. - 3. * t2 + 3. * t2 * t2 - t2 * t2 * t2;
    case eGeoCaptureKernelHart:
        return 1. - 6. * t2 * t2 * t + 15. * t2 * t2 - 10. * t2 * t;
    case eGeoCaptureKernelWyvill:
    default:
        return std::max(0., 1. - (4. / 9.) * t2 * t2 * t2 + (17. / 9.) * t2 * t2 - (22. / 9.) * t2);
    }
}

GeoCaptureCache::GeoCaptureCache(std::size_t maxEntries)
    : _maxEntries(std::max<std::size_t>(maxEntries, 1))
{
}

GeoCaptureConstPtr
GeoCaptureCache::findOrCapture(const GeoCaptureKey& key,
                               const CaptureFunc& capture,
                               std::string* errorMessage)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        for (auto it = _entries.begin(); it != _entries.end(); ++it) {
            if (it->first == key) {
                _entries.splice(_entries.begin(), _entries, it);

                return _entries.front().second;
            }
        }
        ++_captureCount;
    }

    // Captured without the lock so other keys are not held up behind a long capture.
    GeoCaptureConstPtr result = capture(errorMessage);
    if (!result) {
        return result;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    for (auto it = _entries.begin(); it != _entries.end(); ++it) {
        if (it->first == key) {
            _entries.splice(_entries.begin(), _entries, it);

            return _entries.front().second;
        }
    }
    _entries.emplace_front(key, result);
    while (_entries.size() > _maxEntries) {
        _entries.pop_back();
    }

    return result;
}

std::uint64_t
GeoCaptureCache::captureCount() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _captureCount;
}

std::size_t
GeoCaptureCache::size() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _entries.size();
}

void
GeoCaptureCache::clear()
{
    std::lock_guard<std::mutex> lock(_mutex);
    _entries.clear();
}

U64
GeoCaptureCache::combine(U64 seed,
                         U64 value)
{
    return mix(seed ^ mix(value));
}

U64
GeoCaptureCache::combineDouble(U64 seed,
                               double value)
{
    // +0 and -0 capture the same way.
    if (value == 0.) {
        value = 0.;
    }

    return combine(seed, std::bit_cast<U64>(value));
}

U64
GeoCaptureCache::geometryKey(const GeoDetail& detail,
                             const GeoElementMask& mask)
{
    U64 h = combine(detail.position().contentHash(), detail.topology().contentHash());
    h = combine(h, (U64)detail.pointMap().offsetSize());
    h = combine(h, (U64)detail.pointCount());
    h = combine(h, (U64)mask.size());
    U64 selected = 0;
    for (std::size_t offset = 0; offset < mask.size(); ++offset) {
        if (mask[offset] && detail.pointMap().isLive((GeoOffset)offset)) {
            h = combine(h, (U64)offset);
            ++selected;
        }
    }

    return combine(h, selected);
}

NATRON_NAMESPACE_EXIT
