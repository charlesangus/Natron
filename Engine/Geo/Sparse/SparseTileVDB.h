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

#ifndef Engine_Geo_Sparse_SparseTileVDB_h
#define Engine_Geo_Sparse_SparseTileVDB_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include <openvdb/version.h>

#include "Global/GlobalDefines.h"

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Sparse/SparseTileField.h"

namespace openvdb {
OPENVDB_USE_VERSION_NAMESPACE
namespace OPENVDB_VERSION_NAME {
    namespace math {
        class Transform;
        template <typename T>
        class Vec3;
    }
}
}

NATRON_NAMESPACE_ENTER

/*
 * Conversion between a SparseTileField and OpenVDB grids, carried as VDB primitives.
 *
 * The field's scalar lattice is the grid transform with voxel size voxelSize whose voxel (0, 0, 0)
 * is centred on origin(); the velocity lattice has voxel size velocityVoxelSize() and its voxel
 * (0, 0, 0) centred on velocityIndexToWorld(0, 0, 0). A grid on the same lattice, possibly
 * shifted by whole voxels, is copied leaf to leaf; any other grid is first resampled onto the
 * lattice with linear interpolation.
 *
 * A voxel is exported active when its value differs from the field's background for that field,
 * and a tile with no such voxel is not exported, so a grid read in and written out again keeps
 * its active voxels. Active tiles of an imported grid are voxelized, and inactive tiles carry no
 * values, so they read as the field's background.
 */

enum class SparseTileVDBClass {
    eUnknown,
    eFogVolume,
    eLevelSet,
};

inline constexpr const char* kSparseTileVelocityGridName = "vel";

std::shared_ptr<openvdb::math::Transform> sparseTileFieldTransform(const SparseTileField& field);

std::shared_ptr<openvdb::math::Transform> sparseTileVelocityTransform(const SparseTileField& field);

/**
 * @brief Whether a grid with @p transform is copied leaf to leaf into @p field's scalar lattice
 * (@p velocity false) or velocity lattice (true) instead of being resampled.
 **/
bool sparseTileTransformAligned(const SparseTileField& field,
                                const openvdb::math::Transform& transform,
                                bool velocity);

// Import. Scalar and vector grids add their tiles to the field's active set: tiles that enter it
// take the backgrounds of every field before the grid's values are written over them. Voxels the
// grid has no leaf for keep their values. Each returns false with @p error set when the field
// index is out of range, the grid is null or not of the field's value type, resampling fails, or
// the grid reaches tiles past [kSparseTileCoordMin, kSparseTileCoordMax].

bool sparseTileImportScalar(SparseTileField& field,
                            int fieldIndex,
                            const GeoVDBGridBaseConstPtr& grid,
                            std::string* error);

bool sparseTileImportVector(SparseTileField& field,
                            int fieldIndex,
                            const GeoVDBGridBaseConstPtr& grid,
                            std::string* error);

/**
 * @brief Adds to the active set the tiles a scalar or vector grid would add, without reading its
 * values into any field, so a reader can keep the topology of grids it does not sample. Fails as
 * the imports do, or when the grid is neither a Float nor a Vec3f grid.
 **/
bool sparseTileImportTiles(SparseTileField& field,
                           const GeoVDBGridBaseConstPtr& grid,
                           std::string* error);

/**
 * @brief Reads a Vec3f staggered grid into the velocity lattice, whose tiles are those the scalar
 * active set implies; it never changes the active set. A grid on the lattice writes only the
 * voxels it has leaves for. Any other grid is sampled at every face of every velocity tile,
 * reading its background wherever it has no value there. Fails for a field without the velocity
 * lattice.
 **/
bool sparseTileImportVelocity(SparseTileField& field,
                              const GeoVDBGridBaseConstPtr& grid,
                              std::string* error);

/** @brief As sparseTileImportVelocity(), into staggered field @p fieldIndex; also fails for an out of range index. */
bool sparseTileImportStaggered(SparseTileField& field,
                               int fieldIndex,
                               const GeoVDBGridBaseConstPtr& grid,
                               std::string* error);

// Active values in index space. A Float, Double, Vec3f or Vec3d grid is read as if its index space
// were the field's, whatever its transform: grid voxel (i, j, k) is field voxel (i, j, k). Only
// active values are read, voxels and active tiles alike, so an inactive voxel reads as the field's
// background whatever it holds. Values round to float. Both fail with @p error set for a null grid
// or another value type.

/**
 * @brief A grid value as the field holds it: one float for a scalar, three for a vector, rounded to
 * float. Shared by the import and by writers back into a grid, so both round alike.
 **/
void sparseTileValueToFloats(float v,
                             float* out);
void sparseTileValueToFloats(double v,
                             float* out);
void sparseTileValueToFloats(const openvdb::math::Vec3<float>& v,
                             float* out);
void sparseTileValueToFloats(const openvdb::math::Vec3<double>& v,
                             float* out);

/** @brief Appends, sorted and unique, the tiles that hold the grid's active values. */
bool sparseTileActiveIndexTiles(const GeoVDBGridBaseConstPtr& grid,
                                std::vector<SparseTileCoord>& tiles,
                                std::string* error);

/**
 * @brief Writes the grid's active values into a scalar field (Float, Double) or vector field (Vec3f,
 * Vec3d), leaving the active set as it is: values in tiles the field does not hold are dropped, and
 * voxels the grid has no active value for keep theirs. Also fails for an out of range field index.
 **/
bool sparseTileImportActiveIndexValues(SparseTileField& field,
                                       int fieldIndex,
                                       const GeoVDBGridBaseConstPtr& grid,
                                       std::string* error);

// Export. One grid per field on the field's lattice, never null.

GeoVDBGridBaseConstPtr sparseTileExportScalar(const SparseTileField& field,
                                              int fieldIndex,
                                              SparseTileVDBClass gridClass = SparseTileVDBClass::eFogVolume);

GeoVDBGridBaseConstPtr sparseTileExportVector(const SparseTileField& field,
                                              int fieldIndex);

/** @brief A Vec3f grid of class staggered and vector type contravariant-relative. */
GeoVDBGridBaseConstPtr sparseTileExportVelocity(const SparseTileField& field);

/** @brief As sparseTileExportVelocity(), of staggered field @p fieldIndex, named after it. */
GeoVDBGridBaseConstPtr sparseTileExportStaggered(const SparseTileField& field,
                                                 int fieldIndex);

/**
 * @brief Reads every field of @p field that @p detail has a VDB primitive named after: scalar,
 * vector and staggered fields by their own names, velocity by @p velocityName when the field has
 * the velocity lattice. The first primitive of a name wins; fields with no primitive are left alone.
 **/
bool sparseTileImportFromDetail(SparseTileField& field,
                                const GeoDetail& detail,
                                std::string* error,
                                const std::string& velocityName = kSparseTileVelocityGridName);

/**
 * @brief Appends one VDB primitive per scalar field, then per vector field, then the velocity and
 * one per staggered field when the field has the velocity lattice, named after them; returns their
 * offsets in that order.
 **/
std::vector<GeoOffset> sparseTileExportToDetail(const SparseTileField& field,
                                                GeoDetailBuilder& builder,
                                                const std::string& velocityName = kSparseTileVelocityGridName,
                                                SparseTileVDBClass scalarClass = SparseTileVDBClass::eFogVolume);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Sparse_SparseTileVDB_h
