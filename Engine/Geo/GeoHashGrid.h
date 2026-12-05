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
 * the entries sorted by cell key and then by entry number, the distinct cell keys ascending, where
 * each cell's entries start, and an open-addressed table from cell key to cell number. Positions
 * with a non-finite coordinate are left out.
 *
 * A cell key packs the low 21 bits of each integer cell coordinate, so cells 2^21 apart share a
 * key; a query then also visits the far cell's entries, which a distance test rejects. Immutable
 * once built and safe to query from many threads; the visiting order of a query depends only on
 * the positions and the cell size, never on the number of threads.
 **/
class GeoHashGrid {
public:
    static constexpr std::size_t kNoCell = ~std::size_t(0);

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

    /** @brief The number of cells holding at least one entry. */
    std::size_t cellCount() const
    {
        return _cellKeys.size();
    }

    /** @brief The integer coordinates of the cell holding @p position, which must be finite. */
    std::array<std::int64_t, 3> cellOf(const std::array<double, 3>& position) const;

    static std::uint64_t cellKey(std::int64_t x,
                                 std::int64_t y,
                                 std::int64_t z);

    /** @brief The number of the cell with @p key in cellKeys(), kNoCell when there is none. */
    std::size_t findCell(std::uint64_t key) const
    {
        std::size_t slot = slotOf(key);

        for (;;) {
            const std::uint64_t k = _slotKeys[slot];
            if (k == key) {
                return _slotCells[slot];
            }
            if (k == kEmptySlot) {
                return kNoCell;
            }
            slot = (slot + 1) & _slotMask;
        }
    }

    /** @brief The range of entries() in the cell with @p key, empty when there is none. */
    std::pair<std::size_t, std::size_t> cellRange(std::uint64_t key) const;

    /**
     * @brief Calls @p f(begin, end) for the ranges of entries() in the 27 cells around the cell
     * numbered @p cell, by cell; ranges that follow each other in entries() are passed as one.
     **/
    template <typename F>
    void forEachRangeNearCell(std::size_t cell,
                              F&& f) const
    {
        forEachRangeAround(_cellKeys[cell], f);
    }

    /** @brief As forEachRangeNearCell(), around the cell holding @p position. */
    template <typename F>
    void forEachRangeNear(const std::array<double, 3>& position,
                          F&& f) const
    {
        const std::array<std::int64_t, 3> c = cellOf(position);

        forEachRangeAround(cellKey(c[0], c[1], c[2]), f);
    }

    /**
     * @brief Calls @p f(entry) for every entry in the 27 cells around @p position's cell, by
     * cell and then by ascending entry number. With a cell at least as wide as the query radius,
     * this visits every entry within that radius, and more.
     **/
    template <typename F>
    void forEachNear(const std::array<double, 3>& position,
                     F&& f) const
    {
        forEachRangeNear(position, [&](std::size_t begin, std::size_t end) {
            for (std::size_t k = begin; k < end; ++k) {
                f(_entries[k]);
            }
        });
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
    // Cell keys use 63 bits, so no key is ever all ones.
    static constexpr std::uint64_t kEmptySlot = ~std::uint64_t(0);
    static constexpr std::uint64_t kCoordinateMask = (std::uint64_t(1) << 21) - 1;

    std::size_t slotOf(std::uint64_t key) const
    {
        key ^= key >> 33;
        key *= 0xff51afd7ed558ccdull;
        key ^= key >> 33;

        return (std::size_t)key & _slotMask;
    }

    template <typename F>
    void forEachRangeAround(std::uint64_t key,
                            F& f) const
    {
        // Masked coordinates give the same neighbour keys as the full ones, as cellKey() masks.
        const std::int64_t x = (std::int64_t)((key >> 42) & kCoordinateMask);
        const std::int64_t y = (std::int64_t)((key >> 21) & kCoordinateMask);
        const std::int64_t z = (std::int64_t)(key & kCoordinateMask);
        std::size_t begin = 0;
        std::size_t end = 0;

        for (std::int64_t dx = -1; dx <= 1; ++dx) {
            for (std::int64_t dy = -1; dy <= 1; ++dy) {
                for (std::int64_t dz = -1; dz <= 1; ++dz) {
                    const std::size_t cell = findCell(cellKey(x + dx, y + dy, z + dz));
                    if (cell == kNoCell) {
                        continue;
                    }
                    const std::size_t cellBegin = _cellStarts[cell];
                    const std::size_t cellEnd = _cellStarts[cell + 1];
                    if ((end > begin) && (cellBegin == end)) {
                        end = cellEnd;
                        continue;
                    }
                    if (end > begin) {
                        f(begin, end);
                    }
                    begin = cellBegin;
                    end = cellEnd;
                }
            }
        }
        if (end > begin) {
            f(begin, end);
        }
    }

    double _cellSize;
    double _inverseCellSize;
    std::vector<std::uint32_t> _entries;
    std::vector<std::uint64_t> _cellKeys;
    std::vector<std::uint32_t> _cellStarts;
    std::vector<std::uint64_t> _slotKeys;
    std::vector<std::uint32_t> _slotCells;
    std::size_t _slotMask = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoHashGrid_h
