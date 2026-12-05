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
    std::vector<std::uint64_t> keys(n);
    geoParallelFor((n + kGeoPageMask) >> kGeoPageBits, [&](std::size_t page) {
        const std::size_t begin = page << kGeoPageBits;
        const std::size_t end = std::min(n, begin + kGeoPageSize);
        for (std::size_t i = begin; i < end; ++i) {
            if (!isFinite(positions[i])) {
                keys[i] = kEmptySlot;
                continue;
            }
            const std::array<std::int64_t, 3> c = cellOf(positions[i]);
            keys[i] = cellKey(c[0], c[1], c[2]);
        } }, 2);

    // Numbers the distinct cells as first met in entry order, which the table maps keys to.
    _slotKeys.assign(64, kEmptySlot);
    _slotCells.assign(64, 0);
    _slotMask = 63;
    std::vector<std::uint32_t> cellOfEntry(n);
    std::size_t kept = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint64_t key = keys[i];
        if (key == kEmptySlot) {
            continue;
        }
        ++kept;
        std::size_t slot = slotOf(key);
        while ((_slotKeys[slot] != key) && (_slotKeys[slot] != kEmptySlot)) {
            slot = (slot + 1) & _slotMask;
        }
        if (_slotKeys[slot] == key) {
            cellOfEntry[i] = _slotCells[slot];
            continue;
        }
        const std::uint32_t cell = (std::uint32_t)_cellKeys.size();
        _cellKeys.push_back(key);
        cellOfEntry[i] = cell;
        if (2 * _cellKeys.size() <= _slotKeys.size()) {
            _slotKeys[slot] = key;
            _slotCells[slot] = cell;
            continue;
        }
        const std::size_t capacity = 2 * _slotKeys.size();
        _slotKeys.assign(capacity, kEmptySlot);
        _slotCells.assign(capacity, 0);
        _slotMask = capacity - 1;
        for (std::size_t c = 0; c < _cellKeys.size(); ++c) {
            std::size_t s = slotOf(_cellKeys[c]);
            while (_slotKeys[s] != kEmptySlot) {
                s = (s + 1) & _slotMask;
            }
            _slotKeys[s] = _cellKeys[c];
            _slotCells[s] = (std::uint32_t)c;
        }
    }

    // Renumbers the cells by ascending key; keys are distinct, so the order is total.
    const std::size_t cells = _cellKeys.size();
    std::vector<std::uint32_t> byKey(cells);
    for (std::size_t c = 0; c < cells; ++c) {
        byKey[c] = (std::uint32_t)c;
    }
    std::sort(byKey.begin(), byKey.end(), [&](std::uint32_t a, std::uint32_t b) { return _cellKeys[a] < _cellKeys[b]; });
    std::vector<std::uint32_t> rank(cells);
    std::vector<std::uint64_t> sortedKeys(cells);
    for (std::size_t r = 0; r < cells; ++r) {
        rank[byKey[r]] = (std::uint32_t)r;
        sortedKeys[r] = _cellKeys[byKey[r]];
    }
    _cellKeys.swap(sortedKeys);
    for (std::size_t s = 0; s < _slotKeys.size(); ++s) {
        if (_slotKeys[s] != kEmptySlot) {
            _slotCells[s] = rank[_slotCells[s]];
        }
    }

    // A counting sort placing each cell's entries in ascending entry order.
    _cellStarts.assign(cells + 1, 0);
    for (std::size_t i = 0; i < n; ++i) {
        if (keys[i] != kEmptySlot) {
            cellOfEntry[i] = rank[cellOfEntry[i]];
            ++_cellStarts[cellOfEntry[i] + 1];
        }
    }
    for (std::size_t c = 0; c < cells; ++c) {
        _cellStarts[c + 1] += _cellStarts[c];
    }
    std::vector<std::uint32_t> next(_cellStarts.begin(), _cellStarts.end() - 1);
    _entries.resize(kept);
    for (std::size_t i = 0; i < n; ++i) {
        if (keys[i] != kEmptySlot) {
            _entries[next[cellOfEntry[i]]++] = (std::uint32_t)i;
        }
    }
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
    const std::size_t cell = findCell(key);

    if (cell == kNoCell) {
        return std::make_pair(std::size_t(0), std::size_t(0));
    }

    return std::make_pair((std::size_t)_cellStarts[cell], (std::size_t)_cellStarts[cell + 1]);
}

NATRON_NAMESPACE_EXIT
