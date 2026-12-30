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

#include "SparseTileVDB.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoOpenVDBTools.h"

#include "Engine/Geo/GeoPage.h"

#include "Engine/Geo/GeoVDBConvert.h"

NATRON_NAMESPACE_ENTER

namespace {

static_assert(sizeof(openvdb::Vec3f) == 3 * sizeof(float), "a Vec3f leaf copies as interleaved floats");

struct Lattice {
    double voxelSize;
    SparseTileVec3d centre;
};

Lattice
scalarLattice(const SparseTileField& field)
{
    return { field.voxelSize(), field.origin() };
}

Lattice
velocityLattice(const SparseTileField& field)
{
    return { field.velocityVoxelSize(), field.velocityIndexToWorld({ 0., 0., 0. }) };
}

std::shared_ptr<openvdb::math::Transform>
latticeTransform(const Lattice& lattice)
{
    std::shared_ptr<openvdb::math::Transform> xform = openvdb::math::Transform::createLinearTransform(lattice.voxelSize);
    if ((lattice.centre[0] != 0.) || (lattice.centre[1] != 0.) || (lattice.centre[2] != 0.)) {
        xform->postTranslate(openvdb::Vec3d(lattice.centre[0], lattice.centre[1], lattice.centre[2]));
    }

    return xform;
}

// 64-bit so that a grid coordinate minus the shift cannot overflow; the difference is then checked
// against the representable voxel indices.
typedef std::array<std::int64_t, 3> VoxelShift;

constexpr std::int64_t kMinVoxel = static_cast<std::int64_t>(kSparseTileCoordMin) * kSparseTileDim;
constexpr std::int64_t kMaxVoxel = static_cast<std::int64_t>(kSparseTileCoordMax) * kSparseTileDim + kSparseTileDim - 1;
// Past 2^62 a shift is not exact in double anyway, and every int32 grid coordinate minus it still
// fits int64.
constexpr double kMaxShift = 4611686018427387904.;

bool
voxelRepresentable(std::int64_t v)
{
    return v >= kMinVoxel && v <= kMaxVoxel;
}

// The grid index of the lattice's voxel (0, 0, 0), when the transform is the lattice up to a
// whole-voxel shift.
bool
latticeOffset(const openvdb::math::Transform& xform,
              const Lattice& lattice,
              VoxelShift* offset)
{
    if (!xform.isLinear()) {
        return false;
    }
    const openvdb::Vec3d zero(0., 0., 0.);
    const openvdb::Vec3d w0 = xform.indexToWorld(zero);
    const double tolerance = 1e-6 * lattice.voxelSize;
    for (int a = 0; a < 3; ++a) {
        openvdb::Vec3d unit = zero;
        unit[a] = 1.;
        const openvdb::Vec3d step = xform.indexToWorld(unit) - w0;
        for (int b = 0; b < 3; ++b) {
            const double expected = (a == b) ? lattice.voxelSize : 0.;
            if (!(std::abs(step[b] - expected) <= tolerance)) {
                return false;
            }
        }
    }
    const openvdb::Vec3d index = xform.worldToIndex(openvdb::Vec3d(lattice.centre[0], lattice.centre[1], lattice.centre[2]));
    VoxelShift shift;
    for (int a = 0; a < 3; ++a) {
        const double r = std::round(index[a]);
        if (!(std::abs(index[a] - r) <= 1e-4) || !(std::abs(r) <= kMaxShift)) {
            return false;
        }
        shift[static_cast<std::size_t>(a)] = static_cast<std::int64_t>(r);
    }
    if (offset) {
        *offset = shift;
    }

    return true;
}

bool
fail(std::string* error,
     const std::string& message)
{
    if (error) {
        *error = message;
    }

    return false;
}

bool
differs(float a,
        float b)
{
    return a != b;
}

bool
differs(const openvdb::Vec3f& a,
        const openvdb::Vec3f& b)
{
    return (a[0] != b[0]) || (a[1] != b[1]) || (a[2] != b[2]);
}

// The grid to read voxels from and the shift taking its index space to the lattice's. Voxelizing
// active tiles lets every value come from a leaf.
template <typename GridT>
bool
prepareSource(const GeoVDBGridBaseConstPtr& base,
              const Lattice& lattice,
              typename GridT::ConstPtr* source,
              VoxelShift* shift,
              std::string* error)
{
    if (!base) {
        return fail(error, "The grid is null.");
    }
    typename GridT::ConstPtr typed = openvdb::gridConstPtrCast<GridT>(base);
    if (!typed) {
        return fail(error, "The grid does not hold the value type of the field it is read into.");
    }
    if (!latticeOffset(typed->transform(), lattice, shift)) {
        GeoVDBResampleParams params;
        params.interpolation = eGeoVDBInterpolationLinear;
        params.rebuildSdf = false;
        std::string why;
        const GeoVDBGridBaseConstPtr resampled = geoResampleVDB(*typed, *latticeTransform(lattice), params, &why);
        if (!resampled) {
            return fail(error, why);
        }
        typed = openvdb::gridConstPtrCast<GridT>(resampled);
        if (!typed) {
            return fail(error, "Resampling changed the grid's value type.");
        }
        *shift = { 0, 0, 0 };
    }
    if (typed->tree().activeTileCount() > 0) {
        typename GridT::Ptr copy = typed->deepCopy();
        copy->tree().voxelizeActiveTiles(true);
        typed = copy;
    }
    *source = typed;

    return true;
}

// Fails when a leaf lands, after the shift, on voxels no tile can hold.
template <typename GridT>
bool
tilesOfLeaves(const GridT& grid,
              const VoxelShift& shift,
              std::vector<SparseTileCoord>& tiles,
              std::string* error)
{
    for (auto it = grid.tree().cbeginLeaf(); it; ++it) {
        const openvdb::Coord origin = it->origin();
        const std::int64_t lo64[3] = { origin.x() - shift[0], origin.y() - shift[1], origin.z() - shift[2] };
        for (int a = 0; a < 3; ++a) {
            if (!voxelRepresentable(lo64[a]) || !voxelRepresentable(lo64[a] + kSparseTileDim - 1)) {
                return fail(error, "A leaf of the grid lands at voxel index " + std::to_string(lo64[a]) + ", outside the tiles whose voxel indices fit 32 bits.");
            }
        }
        const int lo[3] = { static_cast<int>(lo64[0]), static_cast<int>(lo64[1]), static_cast<int>(lo64[2]) };
        for (int tx = lo[0] >> kSparseTileLog2; tx <= (lo[0] + kSparseTileDim - 1) >> kSparseTileLog2; ++tx) {
            for (int ty = lo[1] >> kSparseTileLog2; ty <= (lo[1] + kSparseTileDim - 1) >> kSparseTileLog2; ++ty) {
                for (int tz = lo[2] >> kSparseTileLog2; tz <= (lo[2] + kSparseTileDim - 1) >> kSparseTileLog2; ++tz) {
                    tiles.push_back({ tx, ty, tz });
                }
            }
        }
    }
    std::sort(tiles.begin(), tiles.end());
    tiles.erase(std::unique(tiles.begin(), tiles.end()), tiles.end());

    return true;
}

// Copies every leaf of @p grid into @p dst, which holds @p components floats per voxel. A leaf
// on a tile boundary is one memcpy; a shifted leaf is scattered voxel by voxel over up to eight
// tiles. tilesOfLeaves() has checked that every leaf lands on representable voxels.
template <typename GridT>
void
copyLeaves(const GridT& grid,
           const VoxelShift& shift,
           const SparseTileTopology& topology,
           int components,
           float* dst)
{
    const std::size_t voxelBytes = static_cast<std::size_t>(components) * sizeof(float);
    for (auto it = grid.tree().cbeginLeaf(); it; ++it) {
        const openvdb::Coord origin = it->origin();
        const int lo[3] = { static_cast<int>(origin.x() - shift[0]), static_cast<int>(origin.y() - shift[1]), static_cast<int>(origin.z() - shift[2]) };
        const char* src = reinterpret_cast<const char*>(it->buffer().data());
        if (((lo[0] | lo[1] | lo[2]) & (kSparseTileDim - 1)) == 0) {
            const std::int32_t slot = topology.slotOf(sparseTileOfVoxel(lo[0], lo[1], lo[2]));
            if (slot >= 0) {
                std::memcpy(dst + static_cast<std::size_t>(slot) * kSparseTileVoxels * components, src, kSparseTileVoxels * voxelBytes);
            }
            continue;
        }
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const int i = lo[0] + x;
                    const int j = lo[1] + y;
                    const int k = lo[2] + z;
                    const std::int32_t slot = topology.slotOf(sparseTileOfVoxel(i, j, k));
                    if (slot < 0) {
                        continue;
                    }
                    const std::size_t local = static_cast<std::size_t>(slot) * kSparseTileVoxels
                        + static_cast<std::size_t>(sparseTileVoxelOffset(i & (kSparseTileDim - 1), j & (kSparseTileDim - 1), k & (kSparseTileDim - 1)));
                    std::memcpy(dst + local * components, src + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z)) * voxelBytes, voxelBytes);
                }
            }
        }
    }
}

template <typename GridT>
bool
importLattice(SparseTileField& field,
              const GeoVDBGridBaseConstPtr& base,
              int components,
              float* (*dataOf)(SparseTileField&, int),
              int fieldIndex,
              std::string* error)
{
    typename GridT::ConstPtr source;
    VoxelShift shift;
    if (!prepareSource<GridT>(base, scalarLattice(field), &source, &shift, error)) {
        return false;
    }
    std::vector<SparseTileCoord> tiles;
    if (!tilesOfLeaves(*source, shift, tiles, error)) {
        return false;
    }
    try {
        field.addTiles(tiles);
    } catch (const std::invalid_argument& e) {
        return fail(error, e.what());
    }
    copyLeaves(*source, shift, field.topology(), components, dataOf(field, fieldIndex));

    return true;
}

template <typename GridT>
bool
importTiles(SparseTileField& field,
            const GeoVDBGridBaseConstPtr& base,
            std::string* error)
{
    typename GridT::ConstPtr source;
    VoxelShift shift;
    if (!prepareSource<GridT>(base, scalarLattice(field), &source, &shift, error)) {
        return false;
    }
    std::vector<SparseTileCoord> tiles;
    if (!tilesOfLeaves(*source, shift, tiles, error)) {
        return false;
    }
    try {
        field.addTiles(tiles);
    } catch (const std::invalid_argument& e) {
        return fail(error, e.what());
    }

    return true;
}

template <typename GridT, typename CoordFn, typename FillFn, typename EachFn>
typename GridT::Ptr
buildGrid(std::size_t count,
          const typename GridT::ValueType& background,
          const EachFn& forEach,
          const CoordFn& coordOf,
          const FillFn& fill)
{
    using LeafT = typename GridT::TreeType::LeafNodeType;
    using ValueT = typename GridT::ValueType;
    typename GridT::Ptr grid = GridT::create(background);
    std::vector<std::unique_ptr<LeafT>> leaves(count);
    forEach([&](std::int32_t slot) {
        const SparseTileCoord c = coordOf(slot);
        std::unique_ptr<LeafT> leaf(new LeafT(openvdb::Coord(c.x << kSparseTileLog2, c.y << kSparseTileLog2, c.z << kSparseTileLog2), background, false));
        ValueT* values = leaf->buffer().data();
        fill(slot, values);
        bool any = false;
        for (int v = 0; v < kSparseTileVoxels; ++v) {
            if (differs(values[v], background)) {
                leaf->setValueOn(static_cast<openvdb::Index>(v));
                any = true;
            }
        }
        if (any) {
            leaves[static_cast<std::size_t>(slot)] = std::move(leaf);
        }
    });
    for (std::unique_ptr<LeafT>& leaf : leaves) {
        if (leaf) {
            grid->tree().addLeaf(leaf.release());
        }
    }

    return grid;
}

template <typename GridT>
void
activeIndexTiles(const GridT& grid,
                 std::vector<SparseTileCoord>& tiles)
{
    using TreeT = typename GridT::TreeType;
    static_assert(TreeT::LeafNodeType::DIM == kSparseTileDim, "a tile is one leaf");
    const std::size_t first = tiles.size();
    for (auto leaf = grid.tree().cbeginLeaf(); leaf; ++leaf) {
        if (!leaf->isEmpty()) {
            const openvdb::Coord o = leaf->origin();
            tiles.push_back(sparseTileOfVoxel(o.x(), o.y(), o.z()));
        }
    }
    auto it = grid.tree().cbeginValueOn();
    it.setMaxDepth(it.getLeafDepth() - 1);
    for (; it; ++it) {
        const openvdb::CoordBBox box = it.getBoundingBox();
        const SparseTileCoord lo = sparseTileOfVoxel(box.min().x(), box.min().y(), box.min().z());
        const SparseTileCoord hi = sparseTileOfVoxel(box.max().x(), box.max().y(), box.max().z());
        for (std::int64_t x = lo.x; x <= hi.x; ++x) {
            for (std::int64_t y = lo.y; y <= hi.y; ++y) {
                for (std::int64_t z = lo.z; z <= hi.z; ++z) {
                    tiles.push_back({ static_cast<std::int32_t>(x), static_cast<std::int32_t>(y), static_cast<std::int32_t>(z) });
                }
            }
        }
    }
    std::sort(tiles.begin() + static_cast<std::ptrdiff_t>(first), tiles.end());
    tiles.erase(std::unique(tiles.begin() + static_cast<std::ptrdiff_t>(first), tiles.end()), tiles.end());
}

// Grid index space is the field's, so every leaf is exactly one tile and the leaf offset of a
// voxel is its offset in the tile.
template <typename GridT>
void
importActiveIndexValues(SparseTileField& field,
                        float* dst,
                        int components,
                        const GridT& grid)
{
    using TreeT = typename GridT::TreeType;
    using LeafT = typename TreeT::LeafNodeType;
    const SparseTileTopology& topology = field.topology();
    const std::size_t width = static_cast<std::size_t>(components);

    std::vector<const LeafT*> leaves;
    leaves.reserve(grid.tree().leafCount());
    for (auto leaf = grid.tree().cbeginLeaf(); leaf; ++leaf) {
        if (!leaf->isEmpty()) {
            leaves.push_back(&*leaf);
        }
    }
    geoParallelFor(leaves.size(), [&](std::size_t l) {
        const LeafT& leaf = *leaves[l];
        const openvdb::Coord o = leaf.origin();
        const std::int32_t slot = topology.slotOf(sparseTileOfVoxel(o.x(), o.y(), o.z()));
        if (slot < 0) {
            return;
        }
        float* tile = dst + static_cast<std::size_t>(slot) * kSparseTileVoxels * width;
        for (openvdb::Index n = 0; n < LeafT::SIZE; ++n) {
            if (leaf.isValueOn(n)) {
                sparseTileValueToFloats(leaf.getValue(n), tile + static_cast<std::size_t>(n) * width);
            }
        } }, 2);

    struct TileFill {
        std::int32_t slot;
        openvdb::CoordBBox box;
        float value[3];
    };
    std::vector<TileFill> fills;
    auto it = grid.tree().cbeginValueOn();
    it.setMaxDepth(it.getLeafDepth() - 1);
    for (; it; ++it) {
        TileFill fill { -1, it.getBoundingBox(), { 0.f, 0.f, 0.f } };
        sparseTileValueToFloats(*it, fill.value);
        const SparseTileCoord lo = sparseTileOfVoxel(fill.box.min().x(), fill.box.min().y(), fill.box.min().z());
        const SparseTileCoord hi = sparseTileOfVoxel(fill.box.max().x(), fill.box.max().y(), fill.box.max().z());
        for (std::int64_t tx = lo.x; tx <= hi.x; ++tx) {
            for (std::int64_t ty = lo.y; ty <= hi.y; ++ty) {
                for (std::int64_t tz = lo.z; tz <= hi.z; ++tz) {
                    fill.slot = topology.slotOf({ static_cast<std::int32_t>(tx), static_cast<std::int32_t>(ty), static_cast<std::int32_t>(tz) });
                    if (fill.slot >= 0) {
                        fills.push_back(fill);
                    }
                }
            }
        }
    }
    geoParallelFor(fills.size(), [&](std::size_t f) {
        const TileFill& fill = fills[f];
        const SparseTileCoord c = topology.coordOf(fill.slot);
        const openvdb::Coord origin(c.x << kSparseTileLog2, c.y << kSparseTileLog2, c.z << kSparseTileLog2);
        const bool whole = fill.box.isInside(openvdb::CoordBBox(origin, origin.offsetBy(kSparseTileDim - 1)));
        float* tile = dst + static_cast<std::size_t>(fill.slot) * kSparseTileVoxels * width;
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    if (!whole && !fill.box.isInside(origin.offsetBy(x, y, z))) {
                        continue;
                    }
                    float* voxel = tile + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z)) * width;
                    for (std::size_t c3 = 0; c3 < width; ++c3) {
                        voxel[c3] = fill.value[c3];
                    }
                }
            }
        } }, 2);
}

float*
scalarDataOf(SparseTileField& field,
             int fieldIndex)
{
    return field.scalarData(fieldIndex);
}

float*
vectorDataOf(SparseTileField& field,
             int fieldIndex)
{
    return field.vectorData(fieldIndex);
}

} // anonymous namespace

void
sparseTileValueToFloats(float v,
                        float* out)
{
    out[0] = v;
}

void
sparseTileValueToFloats(double v,
                        float* out)
{
    out[0] = static_cast<float>(v);
}

void
sparseTileValueToFloats(const openvdb::Vec3f& v,
                        float* out)
{
    out[0] = v[0];
    out[1] = v[1];
    out[2] = v[2];
}

void
sparseTileValueToFloats(const openvdb::Vec3d& v,
                        float* out)
{
    out[0] = static_cast<float>(v[0]);
    out[1] = static_cast<float>(v[1]);
    out[2] = static_cast<float>(v[2]);
}

std::shared_ptr<openvdb::math::Transform>
sparseTileFieldTransform(const SparseTileField& field)
{
    return latticeTransform(scalarLattice(field));
}

std::shared_ptr<openvdb::math::Transform>
sparseTileVelocityTransform(const SparseTileField& field)
{
    return latticeTransform(velocityLattice(field));
}

bool
sparseTileTransformAligned(const SparseTileField& field,
                           const openvdb::math::Transform& transform,
                           bool velocity)
{
    return latticeOffset(transform, velocity ? velocityLattice(field) : scalarLattice(field), nullptr);
}

bool
sparseTileImportScalar(SparseTileField& field,
                       int fieldIndex,
                       const GeoVDBGridBaseConstPtr& grid,
                       std::string* error)
{
    if ((fieldIndex < 0) || (fieldIndex >= field.scalarFieldCount())) {
        return fail(error, "The scalar field index is out of range.");
    }
    geoInitializeOpenVDB();

    return importLattice<openvdb::FloatGrid>(field, grid, 1, scalarDataOf, fieldIndex, error);
}

bool
sparseTileImportVector(SparseTileField& field,
                       int fieldIndex,
                       const GeoVDBGridBaseConstPtr& grid,
                       std::string* error)
{
    if ((fieldIndex < 0) || (fieldIndex >= field.vectorFieldCount())) {
        return fail(error, "The vector field index is out of range.");
    }
    geoInitializeOpenVDB();

    return importLattice<openvdb::Vec3fGrid>(field, grid, 3, vectorDataOf, fieldIndex, error);
}

bool
sparseTileImportTiles(SparseTileField& field,
                      const GeoVDBGridBaseConstPtr& grid,
                      std::string* error)
{
    geoInitializeOpenVDB();
    if (openvdb::gridConstPtrCast<openvdb::FloatGrid>(grid)) {
        return importTiles<openvdb::FloatGrid>(field, grid, error);
    }
    if (openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(grid)) {
        return importTiles<openvdb::Vec3fGrid>(field, grid, error);
    }

    return fail(error, grid ? "The grid is neither a Float nor a Vec3f grid." : "The grid is null.");
}

namespace {

// Reads a Vec3f staggered grid into the three component arrays @p dst of the velocity lattice.
bool
importStaggered(SparseTileField& field,
                const GeoVDBGridBaseConstPtr& base,
                const std::array<float*, 3>& dst,
                std::string* error)
{
    geoInitializeOpenVDB();
    if (!field.hasVelocityLattice()) {
        return fail(error, "The field has no velocity lattice to read a velocity grid into.");
    }
    if (!base) {
        return fail(error, "The grid is null.");
    }
    const openvdb::Vec3fGrid::ConstPtr typed = openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(base);
    if (!typed) {
        return fail(error, "The velocity grid is not a Vec3f grid.");
    }
    const SparseTileTopology& topology = field.velocityTopology();
    VoxelShift shift;
    if (latticeOffset(typed->transform(), velocityLattice(field), &shift)) {
        openvdb::Vec3fGrid::ConstPtr source = typed;
        if (typed->tree().activeTileCount() > 0) {
            openvdb::Vec3fGrid::Ptr copy = typed->deepCopy();
            copy->tree().voxelizeActiveTiles(true);
            source = copy;
        }
        for (auto it = source->tree().cbeginLeaf(); it; ++it) {
            const openvdb::Coord origin = it->origin();
            const openvdb::Vec3f* values = it->buffer().data();
            for (int x = 0; x < kSparseTileDim; ++x) {
                for (int y = 0; y < kSparseTileDim; ++y) {
                    for (int z = 0; z < kSparseTileDim; ++z) {
                        const std::int64_t i64 = origin.x() - shift[0] + x;
                        const std::int64_t j64 = origin.y() - shift[1] + y;
                        const std::int64_t k64 = origin.z() - shift[2] + z;
                        if (!voxelRepresentable(i64) || !voxelRepresentable(j64) || !voxelRepresentable(k64)) {
                            continue;
                        }
                        const int i = static_cast<int>(i64);
                        const int j = static_cast<int>(j64);
                        const int k = static_cast<int>(k64);
                        const std::int32_t slot = topology.slotOf(sparseTileOfVoxel(i, j, k));
                        if (slot < 0) {
                            continue;
                        }
                        const std::size_t at = static_cast<std::size_t>(slot) * kSparseTileVoxels
                            + static_cast<std::size_t>(sparseTileVoxelOffset(i & (kSparseTileDim - 1), j & (kSparseTileDim - 1), k & (kSparseTileDim - 1)));
                        const openvdb::Vec3f& v = values[sparseTileVoxelOffset(x, y, z)];
                        dst[0][at] = v[0];
                        dst[1][at] = v[1];
                        dst[2][at] = v[2];
                    }
                }
            }
        }

        return true;
    }

    // Component a of a staggered grid's voxel s sits half a voxel below s along a, so the
    // storage index to interpolate at is the face's index plus half a voxel along a.
    const openvdb::math::Transform& xform = typed->transform();
    const openvdb::Vec3fTree& tree = typed->tree();
    const SparseTileField& constField = field;
    field.forEachVelocityTile([&](std::int32_t slot) {
        const SparseTileCoord c = topology.coordOf(slot);
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const int i = (c.x << kSparseTileLog2) + x;
                    const int j = (c.y << kSparseTileLog2) + y;
                    const int k = (c.z << kSparseTileLog2) + z;
                    const std::size_t at = static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                    for (int a = 0; a < 3; ++a) {
                        const SparseTileVec3d face = constField.velocityFaceToWorld(a, i, j, k);
                        openvdb::Vec3d index = xform.worldToIndex(openvdb::Vec3d(face[0], face[1], face[2]));
                        index[a] += 0.5;
                        openvdb::Vec3f sample(0.f, 0.f, 0.f);
                        openvdb::tools::BoxSampler::sample(tree, index, sample);
                        dst[static_cast<std::size_t>(a)][at] = sample[a];
                    }
                }
            }
        }
    });

    return true;
} // importStaggered

openvdb::Vec3fGrid::Ptr
exportStaggered(const SparseTileField& field,
                const std::array<const float*, 3>& data,
                const SparseTileVec3f& bg)
{
    geoInitializeOpenVDB();
    openvdb::Vec3fGrid::Ptr grid = buildGrid<openvdb::Vec3fGrid>(
        field.velocityTileCount(), openvdb::Vec3f(bg[0], bg[1], bg[2]),
        [&](const std::function<void(std::int32_t)>& body) { field.forEachVelocityTile(body); },
        [&](std::int32_t slot) { return field.velocityTopology().coordOf(slot); },
        [&](std::int32_t slot, openvdb::Vec3f* dst) {
            const std::size_t base = static_cast<std::size_t>(slot) * kSparseTileVoxels;
            for (int v = 0; v < kSparseTileVoxels; ++v) {
                dst[v] = openvdb::Vec3f(data[0][base + static_cast<std::size_t>(v)], data[1][base + static_cast<std::size_t>(v)], data[2][base + static_cast<std::size_t>(v)]);
            }
        });
    grid->setTransform(sparseTileVelocityTransform(field));
    grid->setGridClass(openvdb::GRID_STAGGERED);
    grid->setVectorType(openvdb::VEC_CONTRAVARIANT_RELATIVE);

    return grid;
}

} // anonymous namespace

bool
sparseTileImportVelocity(SparseTileField& field,
                         const GeoVDBGridBaseConstPtr& base,
                         std::string* error)
{
    return importStaggered(field, base, { field.velocityData(0), field.velocityData(1), field.velocityData(2) }, error);
}

bool
sparseTileImportStaggered(SparseTileField& field,
                          int fieldIndex,
                          const GeoVDBGridBaseConstPtr& grid,
                          std::string* error)
{
    if ((fieldIndex < 0) || (fieldIndex >= field.staggeredFieldCount())) {
        return fail(error, "The staggered field index is out of range.");
    }

    return importStaggered(field, grid, { field.staggeredData(fieldIndex, 0), field.staggeredData(fieldIndex, 1), field.staggeredData(fieldIndex, 2) }, error);
}

bool
sparseTileActiveIndexTiles(const GeoVDBGridBaseConstPtr& grid,
                           std::vector<SparseTileCoord>& tiles,
                           std::string* error)
{
    geoInitializeOpenVDB();
    if (!grid) {
        return fail(error, "The grid is null.");
    }
    if (const openvdb::FloatGrid::ConstPtr g = openvdb::gridConstPtrCast<openvdb::FloatGrid>(grid)) {
        activeIndexTiles(*g, tiles);
    } else if (const openvdb::DoubleGrid::ConstPtr g = openvdb::gridConstPtrCast<openvdb::DoubleGrid>(grid)) {
        activeIndexTiles(*g, tiles);
    } else if (const openvdb::Vec3fGrid::ConstPtr g = openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(grid)) {
        activeIndexTiles(*g, tiles);
    } else if (const openvdb::Vec3dGrid::ConstPtr g = openvdb::gridConstPtrCast<openvdb::Vec3dGrid>(grid)) {
        activeIndexTiles(*g, tiles);
    } else {
        return fail(error, "The grid holds neither float nor double numbers or vectors.");
    }

    return true;
}

bool
sparseTileImportActiveIndexValues(SparseTileField& field,
                                  int fieldIndex,
                                  const GeoVDBGridBaseConstPtr& grid,
                                  std::string* error)
{
    geoInitializeOpenVDB();
    if (!grid) {
        return fail(error, "The grid is null.");
    }
    const bool scalar = grid->isType<openvdb::FloatGrid>() || grid->isType<openvdb::DoubleGrid>();
    const bool vector = grid->isType<openvdb::Vec3fGrid>() || grid->isType<openvdb::Vec3dGrid>();
    if (!scalar && !vector) {
        return fail(error, "The grid holds neither float nor double numbers or vectors.");
    }
    if (scalar && ((fieldIndex < 0) || (fieldIndex >= field.scalarFieldCount()))) {
        return fail(error, "The scalar field index is out of range.");
    }
    if (vector && ((fieldIndex < 0) || (fieldIndex >= field.vectorFieldCount()))) {
        return fail(error, "The vector field index is out of range.");
    }
    if (const openvdb::FloatGrid::ConstPtr g = openvdb::gridConstPtrCast<openvdb::FloatGrid>(grid)) {
        importActiveIndexValues(field, field.scalarData(fieldIndex), 1, *g);
    } else if (const openvdb::DoubleGrid::ConstPtr g = openvdb::gridConstPtrCast<openvdb::DoubleGrid>(grid)) {
        importActiveIndexValues(field, field.scalarData(fieldIndex), 1, *g);
    } else if (const openvdb::Vec3fGrid::ConstPtr g = openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(grid)) {
        importActiveIndexValues(field, field.vectorData(fieldIndex), 3, *g);
    } else if (const openvdb::Vec3dGrid::ConstPtr g = openvdb::gridConstPtrCast<openvdb::Vec3dGrid>(grid)) {
        importActiveIndexValues(field, field.vectorData(fieldIndex), 3, *g);
    }

    return true;
}

GeoVDBGridBaseConstPtr
sparseTileExportScalar(const SparseTileField& field,
                       int fieldIndex,
                       SparseTileVDBClass gridClass)
{
    geoInitializeOpenVDB();
    const float* data = field.scalarData(fieldIndex);
    openvdb::FloatGrid::Ptr grid = buildGrid<openvdb::FloatGrid>(
        field.tileCount(), field.scalarBackground(fieldIndex),
        [&](const std::function<void(std::int32_t)>& body) { field.forEachTile(body); },
        [&](std::int32_t slot) { return field.topology().coordOf(slot); },
        [&](std::int32_t slot, float* dst) { std::memcpy(dst, data + static_cast<std::size_t>(slot) * kSparseTileVoxels, kSparseTileVoxels * sizeof(float)); });
    grid->setTransform(sparseTileFieldTransform(field));
    grid->setName(field.scalarFieldName(fieldIndex));
    switch (gridClass) {
    case SparseTileVDBClass::eUnknown:
        break;
    case SparseTileVDBClass::eFogVolume:
        grid->setGridClass(openvdb::GRID_FOG_VOLUME);
        break;
    case SparseTileVDBClass::eLevelSet:
        grid->setGridClass(openvdb::GRID_LEVEL_SET);
        break;
    }

    return grid;
}

GeoVDBGridBaseConstPtr
sparseTileExportVector(const SparseTileField& field,
                       int fieldIndex)
{
    geoInitializeOpenVDB();
    const float* data = field.vectorData(fieldIndex);
    const SparseTileVec3f bg = field.vectorBackground(fieldIndex);
    openvdb::Vec3fGrid::Ptr grid = buildGrid<openvdb::Vec3fGrid>(
        field.tileCount(), openvdb::Vec3f(bg[0], bg[1], bg[2]),
        [&](const std::function<void(std::int32_t)>& body) { field.forEachTile(body); },
        [&](std::int32_t slot) { return field.topology().coordOf(slot); },
        [&](std::int32_t slot, openvdb::Vec3f* dst) { std::memcpy(dst, data + static_cast<std::size_t>(slot) * kSparseTileVoxels * 3, kSparseTileVoxels * 3 * sizeof(float)); });
    grid->setTransform(sparseTileFieldTransform(field));
    grid->setName(field.vectorFieldName(fieldIndex));

    return grid;
}

GeoVDBGridBaseConstPtr
sparseTileExportVelocity(const SparseTileField& field)
{
    return exportStaggered(field, { field.velocityData(0), field.velocityData(1), field.velocityData(2) }, field.velocityBackground());
}

GeoVDBGridBaseConstPtr
sparseTileExportStaggered(const SparseTileField& field,
                          int fieldIndex)
{
    openvdb::Vec3fGrid::Ptr grid = exportStaggered(field, { field.staggeredData(fieldIndex, 0), field.staggeredData(fieldIndex, 1), field.staggeredData(fieldIndex, 2) },
                                                   SparseTileVec3f { 0.f, 0.f, 0.f });
    grid->setName(field.staggeredFieldName(fieldIndex));

    return grid;
}

bool
sparseTileImportFromDetail(SparseTileField& field,
                           const GeoDetail& detail,
                           std::string* error,
                           const std::string& velocityName)
{
    std::map<std::string, GeoVDBGridBaseConstPtr> byName;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) == eGeoPrimitiveVDB) {
            byName.emplace(std::string(geoVDBName(detail, prim)), geoVDBGrid(detail, prim));
        }
    });
    for (int f = 0; f < field.scalarFieldCount(); ++f) {
        const auto found = byName.find(field.scalarFieldName(f));
        if ((found != byName.end()) && !sparseTileImportScalar(field, f, found->second, error)) {
            return false;
        }
    }
    for (int f = 0; f < field.vectorFieldCount(); ++f) {
        const auto found = byName.find(field.vectorFieldName(f));
        if ((found != byName.end()) && !sparseTileImportVector(field, f, found->second, error)) {
            return false;
        }
    }
    const auto velocity = field.hasVelocityLattice() ? byName.find(velocityName) : byName.end();
    if ((velocity != byName.end()) && !sparseTileImportVelocity(field, velocity->second, error)) {
        return false;
    }
    for (int f = 0; field.hasVelocityLattice() && (f < field.staggeredFieldCount()); ++f) {
        const auto found = byName.find(field.staggeredFieldName(f));
        if ((found != byName.end()) && !sparseTileImportStaggered(field, f, found->second, error)) {
            return false;
        }
    }

    return true;
}

std::vector<GeoOffset>
sparseTileExportToDetail(const SparseTileField& field,
                         GeoDetailBuilder& builder,
                         const std::string& velocityName,
                         SparseTileVDBClass scalarClass)
{
    std::vector<GeoOffset> prims;
    for (int f = 0; f < field.scalarFieldCount(); ++f) {
        prims.push_back(geoAppendVDB(builder, sparseTileExportScalar(field, f, scalarClass), field.scalarFieldName(f)));
    }
    for (int f = 0; f < field.vectorFieldCount(); ++f) {
        prims.push_back(geoAppendVDB(builder, sparseTileExportVector(field, f), field.vectorFieldName(f)));
    }
    if (field.hasVelocityLattice()) {
        prims.push_back(geoAppendVDB(builder, sparseTileExportVelocity(field), velocityName));
        for (int f = 0; f < field.staggeredFieldCount(); ++f) {
            prims.push_back(geoAppendVDB(builder, sparseTileExportStaggered(field, f), field.staggeredFieldName(f)));
        }
    }

    return prims;
}

NATRON_NAMESPACE_EXIT
