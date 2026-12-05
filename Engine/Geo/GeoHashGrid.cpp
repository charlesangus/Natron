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

#include "GeoHashGrid.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

#include "Engine/Geo/GeoPage.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr std::uint64_t kCoordinateMask = (std::uint64_t(1) << 21) - 1;
// Far inside the int64 range, so a cell coordinate plus or minus one still converts exactly.
constexpr double kCoordinateLimit = 4611686018427387904.; // 2^62

bool
isFinite(const std::array<double, 3>& p)
{
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}
} // anonymous namespace

GeoHashGrid::GeoHashGrid(std::span<const std::array<double, 3>> positions,
                         double cellSize)
    : _cellSize(cellSize)
    , _inverseCellSize(1. / cellSize)
{
    if (!(cellSize > 0.) || !std::isfinite(cellSize) || !std::isfinite(_inverseCellSize)) {
        throw std::invalid_argument("GeoHashGrid: the cell size must be positive and finite");
    }
    if (positions.size() > (std::size_t)std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error("GeoHashGrid: more than 2^32 - 1 positions");
    }

    const std::size_t n = positions.size();
    std::vector<std::pair<std::uint64_t, std::uint32_t>> keyed(n);
    std::vector<char> finite(n, 0);
    geoParallelFor((n + kGeoPageMask) >> kGeoPageBits, [&](std::size_t page) {
        const std::size_t begin = page << kGeoPageBits;
        const std::size_t end = std::min(n, begin + kGeoPageSize);
        for (std::size_t i = begin; i < end; ++i) {
            if (!isFinite(positions[i])) {
                continue;
            }
            const std::array<std::int64_t, 3> c = cellOf(positions[i]);
            keyed[i] = std::make_pair(cellKey(c[0], c[1], c[2]), (std::uint32_t)i);
            finite[i] = 1;
        } }, 2);

    std::size_t kept = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (finite[i]) {
            keyed[kept++] = keyed[i];
        }
    }
    keyed.resize(kept);
    // Every pair is distinct, so the order is total and the same however the sort runs.
    std::sort(keyed.begin(), keyed.end());

    _entries.resize(kept);
    for (std::size_t k = 0; k < kept; ++k) {
        _entries[k] = keyed[k].second;
        if ((k == 0) || (keyed[k].first != keyed[k - 1].first)) {
            _cellKeys.push_back(keyed[k].first);
            _cellStarts.push_back((std::uint32_t)k);
        }
    }
    _cellStarts.push_back((std::uint32_t)kept);
}

std::array<std::int64_t, 3>
GeoHashGrid::cellOf(const std::array<double, 3>& position) const
{
    std::array<std::int64_t, 3> c;

    for (std::size_t k = 0; k < 3; ++k) {
        const double cell = std::floor(position[k] * _inverseCellSize);
        c[k] = (std::int64_t)std::max(-kCoordinateLimit, std::min(kCoordinateLimit, cell));
    }

    return c;
}

std::uint64_t
GeoHashGrid::cellKey(std::int64_t x,
                     std::int64_t y,
                     std::int64_t z)
{
    return (((std::uint64_t)x & kCoordinateMask) << 42) | (((std::uint64_t)y & kCoordinateMask) << 21) | ((std::uint64_t)z & kCoordinateMask);
}

std::pair<std::size_t, std::size_t>
GeoHashGrid::cellRange(std::uint64_t key) const
{
    const std::vector<std::uint64_t>::const_iterator found = std::lower_bound(_cellKeys.begin(), _cellKeys.end(), key);

    if ((found == _cellKeys.end()) || (*found != key)) {
        return std::make_pair(std::size_t(0), std::size_t(0));
    }
    const std::size_t cell = (std::size_t)(found - _cellKeys.begin());

    return std::make_pair((std::size_t)_cellStarts[cell], (std::size_t)_cellStarts[cell + 1]);
}

NATRON_NAMESPACE_EXIT
