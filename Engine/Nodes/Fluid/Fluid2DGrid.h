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

#ifndef Engine_Nodes_Fluid_Fluid2DGrid_h
#define Engine_Nodes_Fluid_Fluid2DGrid_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What lies beyond the domain edge. The values are stored in params structs the GPU
 * kernels read, so they are fixed.
 *
 * Open: the edge samples repeat, so material leaves freely. Closed: the same, and the face
 * velocities on the domain walls are zero. Padded: everything beyond the edge is empty and at
 * rest, so material that crosses it is lost.
 **/
enum Fluid2DBoundaryEnum {
    eFluid2DBoundaryOpen = 0,
    eFluid2DBoundaryClosed = 1,
    eFluid2DBoundaryPadded = 2,
};

/** @brief How a field is carried along the velocity. Stable values, see Fluid2DBoundaryEnum. */
enum Fluid2DAdvectionEnum {
    eFluid2DAdvectionSemiLagrangian = 0,
    eFluid2DAdvectionMacCormack = 1,
    eFluid2DAdvectionBfecc = 2,
};

/**
 * @brief A staggered (MAC) grid of width x height cells. Density, temperature, fuel and flame
 * sit at cell centres; the x velocity u sits on the vertical faces and the y velocity v on the horizontal
 * ones, so there are width + 1 columns of u and height + 1 rows of v. Velocities are in cells
 * per unit time. Cell (i, j) spans [i, i + 1] x [j, j + 1] in grid units, and its centre is at
 * (i + 0.5, j + 0.5); u(i, j) is at (i, j + 0.5) and v(i, j) at (i + 0.5, j).
 *
 * Storage is plain row-major float arrays with explicit strides, y = 0 first, so a GPU buffer
 * can mirror it with the same indexing: the cell-centred fields index j * width + i,
 * u indexes j * (width + 1) + i, v indexes j * width + i with height + 1 rows.
 **/
struct Fluid2DGrid {
    int width = 0;
    int height = 0;
    std::vector<float> density;
    std::vector<float> temperature;
    std::vector<float> fuel;
    /** @brief The burn rate, in fuel per frame, decaying over the flame lifetime. */
    std::vector<float> flame;
    std::vector<float> u;
    std::vector<float> v;

    Fluid2DGrid() { }

    /** @brief A zeroed grid. */
    Fluid2DGrid(int w,
                int h);

    int cellStride() const { return width; }
    int uStride() const { return width + 1; }
    int vStride() const { return width; }

    std::size_t cellCount() const { return (std::size_t)width * (std::size_t)height; }
    std::size_t uCount() const { return (std::size_t)(width + 1) * (std::size_t)height; }
    std::size_t vCount() const { return (std::size_t)width * (std::size_t)(height + 1); }

    bool operator==(const Fluid2DGrid& other) const;
};

/**
 * @brief The bounds of the image fluid2DPack() writes for a grid of this size: one pixel wider
 * than the grid, to hold the extra faces, and one block of height + 1 rows tall, or two with
 * withFire, with its lower-left corner at origin.
 **/
RectI fluid2DPackedBounds(int width,
                          int height,
                          int originX = 0,
                          int originY = 0,
                          bool withFire = true);

/**
 * @brief The grid as one four-channel float image of one or two blocks. In the lower block pixel
 * (i, j) holds R density, G temperature of the cell (i, j) and B u(i, j), A v(i, j); the extra
 * column and row hold only faces, their cell channels zero. Only when fuel or flame is non-zero
 * anywhere, an upper block, height + 1 rows up, holds R fuel and G flame of the cell (i, j), the
 * rest zero, and the lower block's top-right pixel has A 1 to say so; without it fuel and flame
 * unpack as zero. Returns null for an empty grid.
 **/
ImagePtr fluid2DPack(const Fluid2DGrid& grid,
                     int originX = 0,
                     int originY = 0);

/**
 * @brief The inverse of fluid2DPack(), exact. Fails, leaving grid untouched, if image is not a
 * four-channel float image at least two pixels wide and two tall.
 **/
bool fluid2DUnpack(const Image& image,
                   Fluid2DGrid* grid);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Fluid_Fluid2DGrid_h
