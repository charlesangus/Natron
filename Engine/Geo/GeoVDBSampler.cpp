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

#include "GeoVDBSampler.h"

NATRON_NAMESPACE_ENTER

namespace {

template <class GridT>
std::unique_ptr<GeoVDBReader>
tryReader(const openvdb::GridBase& grid)
{
    if (!grid.isType<GridT>()) {
        return nullptr;
    }

    return std::make_unique<GeoVDBTypedReader<GridT>>(static_cast<const GridT&>(grid));
}

template <class GridT>
bool
tryForEachActive(const openvdb::GridBase& grid,
                 const std::function<bool(const openvdb::CoordBBox&, double)>& visit,
                 bool* result)
{
    if (!grid.isType<GridT>()) {
        return false;
    }
    *result = true;
    openvdb::CoordBBox box;
    for (typename GridT::ValueOnCIter it = static_cast<const GridT&>(grid).cbeginValueOn(); it; ++it) {
        it.getBoundingBox(box);
        double value = 0.;
        geoVDBToDoubles(*it, &value);
        if (!visit(box, value)) {
            *result = false;
            break;
        }
    }

    return true;
}

} // anonymous namespace

std::unique_ptr<GeoVDBReader>
geoMakeVDBReader(const openvdb::GridBase& grid)
{
    std::unique_ptr<GeoVDBReader> reader = tryReader<openvdb::FloatGrid>(grid);
    if (!reader) {
        reader = tryReader<openvdb::DoubleGrid>(grid);
    }
    if (!reader) {
        reader = tryReader<openvdb::Int32Grid>(grid);
    }
    if (!reader) {
        reader = tryReader<openvdb::Int64Grid>(grid);
    }
    if (!reader) {
        reader = tryReader<openvdb::BoolGrid>(grid);
    }
    if (!reader) {
        reader = tryReader<openvdb::Vec3SGrid>(grid);
    }
    if (!reader) {
        reader = tryReader<openvdb::Vec3DGrid>(grid);
    }
    if (!reader) {
        reader = tryReader<openvdb::Vec3IGrid>(grid);
    }

    return reader;
}

bool
geoVDBIsFloatScalarGrid(const openvdb::GridBase& grid)
{
    return grid.isType<openvdb::FloatGrid>() || grid.isType<openvdb::DoubleGrid>();
}

bool
geoVDBForEachActiveValue(const openvdb::GridBase& grid,
                         const std::function<bool(const openvdb::CoordBBox& box, double value)>& visit)
{
    bool result = false;
    const bool known = tryForEachActive<openvdb::FloatGrid>(grid, visit, &result) || tryForEachActive<openvdb::DoubleGrid>(grid, visit, &result)
        || tryForEachActive<openvdb::Int32Grid>(grid, visit, &result) || tryForEachActive<openvdb::Int64Grid>(grid, visit, &result)
        || tryForEachActive<openvdb::BoolGrid>(grid, visit, &result);

    return known && result;
}

NATRON_NAMESPACE_EXIT
