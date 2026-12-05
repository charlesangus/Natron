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

#ifndef Engine_Geo_GeoHashGrid_h
#define Engine_Geo_GeoHashGrid_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A uniform grid over positions for fixed-radius neighbour queries, stored as flat arrays:
 * the entries sorted by cell key and then by entry number, the distinct cell keys ascending, and
 * where each cell's entries start. Positions with a non-finite coordinate are left out.
 *
 * A cell key packs the low 21 bits of each integer cell coordinate, so cells 2^21 apart share a
 * key; a query then also visits the far cell's entries, which a distance test rejects. Immutable
 * once built and safe to query from many threads; the visiting order of a query depends only on
 * the positions and the cell size, never on the number of threads.
 **/
class GeoHashGrid {
public:
    /** @brief A grid of cubic cells @p cellSize wide, which must be positive and finite. */
    GeoHashGrid(std::span<const std::array<double, 3>> positions,
                double cellSize);

    std::size_t size() const
    {
        return _entries.size();
    }

    double cellSize() const
    {
        return _cellSize;
    }

    /** @brief The integer coordinates of the cell holding @p position, which must be finite. */
    std::array<std::int64_t, 3> cellOf(const std::array<double, 3>& position) const;

    static std::uint64_t cellKey(std::int64_t x,
                                 std::int64_t y,
                                 std::int64_t z);

    /** @brief The range of entries() in the cell with @p key, empty when there is none. */
    std::pair<std::size_t, std::size_t> cellRange(std::uint64_t key) const;

    /**
     * @brief Calls @p f(entry) for every entry in the 27 cells around @p position's cell, by
     * cell and then by ascending entry number. With a cell at least as wide as the query radius,
     * this visits every entry within that radius, and more.
     **/
    template <typename F>
    void forEachNear(const std::array<double, 3>& position,
                     F&& f) const
    {
        const std::array<std::int64_t, 3> c = cellOf(position);

        for (std::int64_t dx = -1; dx <= 1; ++dx) {
            for (std::int64_t dy = -1; dy <= 1; ++dy) {
                for (std::int64_t dz = -1; dz <= 1; ++dz) {
                    const std::pair<std::size_t, std::size_t> range = cellRange(cellKey(c[0] + dx, c[1] + dy, c[2] + dz));
                    for (std::size_t k = range.first; k < range.second; ++k) {
                        f(_entries[k]);
                    }
                }
            }
        }
    }

    /** @brief The entry numbers (indices into the positions), sorted by cell key, then number. */
    const std::vector<std::uint32_t>& entries() const
    {
        return _entries;
    }

    /** @brief The distinct cell keys, ascending. */
    const std::vector<std::uint64_t>& cellKeys() const
    {
        return _cellKeys;
    }

    /** @brief Where each cell of cellKeys() starts in entries(), with entries().size() appended. */
    const std::vector<std::uint32_t>& cellStarts() const
    {
        return _cellStarts;
    }

private:
    double _cellSize;
    double _inverseCellSize;
    std::vector<std::uint32_t> _entries;
    std::vector<std::uint64_t> _cellKeys;
    std::vector<std::uint32_t> _cellStarts;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoHashGrid_h
