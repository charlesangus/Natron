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

#ifndef Engine_Geo_GeoVDBSampler_h
#define Engine_Geo_GeoVDBSampler_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <type_traits>

#include "Engine/Geo/GeoOpenVDB.h"

#pragma push_macro("foreach")
#pragma push_macro("emit")
#undef foreach
#undef emit
#include <openvdb/tools/Interpolation.h>
#pragma pop_macro("emit")
#pragma pop_macro("foreach")

#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

template <class T>
inline constexpr bool kGeoVDBIsVec = openvdb::VecTraits<T>::IsVec;

template <class T>
using GeoVDBElementOf = typename openvdb::VecTraits<T>::ElementType;

/** @brief Writes one value as doubles: three for a vector, 1 or 0 for a bool. */
template <class T>
void
geoVDBToDoubles(const T& value,
                double* out)
{
    if constexpr (kGeoVDBIsVec<T>) {
        for (int c = 0; c < 3; ++c) {
            out[c] = double(value[c]);
        }
    } else if constexpr (std::is_same_v<T, bool>) {
        out[0] = value ? 1. : 0.;
    } else {
        out[0] = double(value);
    }
}

/**
 * @brief Reads one grid, as doubles, on one thread: it holds an unsafe accessor, so each thread
 * makes its own. Index space is OpenVDB's, where voxel (i, j, k) is centred on the integer point
 * (i, j, k) and spans half a voxel either side of it.
 **/
class GeoVDBReader {
public:
    explicit GeoVDBReader(const openvdb::math::Transform& transform)
        : _transform(transform)
    {
    }

    virtual ~GeoVDBReader() = default;

    /** @brief 3 for vector grids, else 1. */
    virtual int components() const = 0;

    /** @brief The voxel's stored value, active or not. */
    virtual void at(const openvdb::Coord& ijk,
                    double* out)
        = 0;

    virtual bool isActive(const openvdb::Coord& ijk) = 0;

    /** @brief At a continuous index-space position: trilinear for floating-point values, else the nearest voxel. */
    virtual void sample(const openvdb::Vec3d& index,
                        double* out)
        = 0;

    /** @brief The value of the voxel containing a continuous index-space position. */
    virtual void sampleNearest(const openvdb::Vec3d& index,
                               double* out)
        = 0;

    void sampleWorld(const openvdb::Vec3d& world,
                     double* out)
    {
        sample(_transform.worldToIndex(world), out);
    }

    openvdb::Vec3d indexToWorld(const openvdb::Vec3d& index) const
    {
        return _transform.indexToWorld(index);
    }

    openvdb::Vec3d worldToIndex(const openvdb::Vec3d& world) const
    {
        return _transform.worldToIndex(world);
    }

    const openvdb::math::Transform& transform() const
    {
        return _transform;
    }

private:
    const openvdb::math::Transform& _transform;
};

template <class GridT>
class GeoVDBTypedReader final : public GeoVDBReader {
public:
    using ValueT = typename GridT::ValueType;

    explicit GeoVDBTypedReader(const GridT& grid)
        : GeoVDBReader(grid.transform())
        , _accessor(grid.getConstUnsafeAccessor())
    {
    }

    int components() const override
    {
        return kGeoVDBIsVec<ValueT> ? 3 : 1;
    }

    void at(const openvdb::Coord& ijk,
            double* out) override
    {
        geoVDBToDoubles(_accessor.getValue(ijk), out);
    }

    bool isActive(const openvdb::Coord& ijk) override
    {
        return _accessor.isValueOn(ijk);
    }

    void sample(const openvdb::Vec3d& index,
                double* out) override
    {
        ValueT value;
        if constexpr (std::is_floating_point_v<GeoVDBElementOf<ValueT>>) {
            openvdb::tools::BoxSampler::sample(_accessor, index, value);
        } else {
            openvdb::tools::PointSampler::sample(_accessor, index, value);
        }
        geoVDBToDoubles(value, out);
    }

    void sampleNearest(const openvdb::Vec3d& index,
                       double* out) override
    {
        ValueT value;
        openvdb::tools::PointSampler::sample(_accessor, index, value);
        geoVDBToDoubles(value, out);
    }

private:
    typename GridT::ConstUnsafeAccessor _accessor;
};

/**
 * @brief A reader for float, double, int32, int64, bool, vec3s, vec3d and vec3i grids; null for
 * any other value type. The grid must outlive it.
 **/
std::unique_ptr<GeoVDBReader> geoMakeVDBReader(const openvdb::GridBase& grid);

/** @brief Whether @p grid holds float or double values. */
bool geoVDBIsFloatScalarGrid(const openvdb::GridBase& grid);

/**
 * @brief Calls @p visit for each active value of a scalar grid (float, double, int32, int64 or
 * bool) in the tree's order: once per active voxel, with a box of that one voxel, and once per
 * active tile, with the tile's whole box, so a sparse grid is never expanded voxel by voxel.
 * Stops as soon as @p visit returns false. False for a grid of another value type or when
 * stopped, true otherwise.
 **/
bool geoVDBForEachActiveValue(const openvdb::GridBase& grid,
                              const std::function<bool(const openvdb::CoordBBox& box, double value)>& visit);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoVDBSampler_h
