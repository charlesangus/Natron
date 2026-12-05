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

#ifndef Engine_Geo_GeoWindingLabels_h
#define Engine_Geo_GeoWindingLabels_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <vector>

#include "Engine/Geo/GeoMeshArrangement.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Winding numbers of operands 0 and 1 over the cells of a mesh arrangement: the connected
 * regions of space its triangles bound.
 *
 * Patches that lie on top of each other (coplanar overlaps, in either operand) form one sheet,
 * which is crossed as a whole. Around every edge where sheets meet, the triangles are sorted by
 * angle and each wedge between two consecutive sheets joins one side of each into a cell.
 * Crossing a sheet from its front to its back adds, per operand, one for every patch of the sheet
 * facing the sheet's way and subtracts one for every patch facing the other way.
 *
 * Every connected group of cells is seeded from the generalized winding number (the sum of solid
 * angles) at a point just in front of its best-shaped triangle, so groups nested inside one
 * another without touching are labelled correctly, then labels spread across the sheets. A
 * constraint that contradicts a label already given is counted in conflicts and skipped: that
 * happens for operands that are not closed or not consistently wound, whose own winding numbers
 * are meaningless, while those of the other operand stay correct.
 **/
struct GeoWindingLabels {
    std::int32_t cellCount = 0;
    // cellWindings[c][k] is the winding number of operand k in cell c.
    std::vector<std::array<std::int32_t, 2>> cellWindings;
    // triangleCells[t][0] is the cell on t's front, the side its normal points to; [1] its back.
    std::vector<std::array<std::int32_t, 2>> triangleCells;
    std::vector<std::int32_t> triangleSheets;
    std::int32_t sheetCount = 0;
    std::int32_t conflicts = 0;
};

/** @brief Triangles of operands other than 0 and 1 bound cells but change no winding number. Independent of thread count. */
GeoWindingLabels geoWindingLabels(const GeoMeshArrangement& arrangement,
                                  int maxThreads = 0);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoWindingLabels_h
