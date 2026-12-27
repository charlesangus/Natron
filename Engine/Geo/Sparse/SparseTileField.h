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

#ifndef Engine_Geo_Sparse_SparseTileField_h
#define Engine_Geo_Sparse_SparseTileField_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/*
 * A sparse grid of dense 8x8x8 tiles. One tile is exactly one openvdb::tree::LeafNode<T, 3>:
 * - index space puts voxel centres on integers, as OpenVDB does;
 * - tile (tx, ty, tz) holds voxels [8*tx, 8*tx + 8) on each axis (its origin is ijk & ~7);
 * - inside a tile, voxel (x, y, z) is stored at offset (x << 6) | (y << 3) | z, the leaf's order.
 * A field's tile is therefore a straight memcpy to or from a leaf buffer.
 *
 * Slots are tiles in ascending (x, y, z) order of their coordinates, so the slot layout depends
 * only on the active set, never on the order tiles were added in.
 *
 * Scalar fields hold 512 floats per slot. Vector fields hold 512 interleaved xyz triples per slot
 * (the Vec3f leaf layout).
 *
 * Velocity is MAC-staggered on its own lattice of voxel size voxelSize * velocityVoxelScale. The two
 * lattices share the lower corner of index voxel 0, so velocity voxel v spans the world box
 * origin - voxelSize / 2 + [v, v + 1) * velocityVoxelSize. As in OpenVDB's staggered grids, the
 * a-component of velocity voxel v sits on the voxel's lower a-face. Velocity is stored as three
 * planar component arrays of 512 floats per velocity slot. Its tiles are derived from the scalar
 * active set: every velocity tile whose box overlaps an active scalar tile's box is a core tile.
 * A velocity voxel's upper a-face is the lower a-face of the next voxel along a, so the upper face
 * of the last overlapping voxel on each positive side can fall in the next tile; that tile is
 * active too, as a face tile, so a pressure projection can write the face between fluid and
 * vacuum. Face tiles extend along a single axis only (no edge or corner tiles), and none is added
 * past kSparseTileCoordMax. A face tile that becomes a core tile enters with the background, as
 * a new tile does, because only its lowest layer held faces of the old region.
 */

inline constexpr int kSparseTileLog2 = 3;
inline constexpr int kSparseTileDim = 1 << kSparseTileLog2;
inline constexpr int kSparseTileVoxels = kSparseTileDim * kSparseTileDim * kSparseTileDim;
inline constexpr int kSparseTileNeighbourCount = 27;
// Tile coordinates span [-2^28, 2^28 - 1], so every voxel index fits the int32 of the voxel API and openvdb::Coord.
inline constexpr std::int32_t kSparseTileCoordMin = INT32_MIN >> kSparseTileLog2;
inline constexpr std::int32_t kSparseTileCoordMax = INT32_MAX >> kSparseTileLog2;

struct SparseTileCoord {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t z = 0;

    bool operator==(const SparseTileCoord& o) const { return x == o.x && y == o.y && z == o.z; }

    bool operator!=(const SparseTileCoord& o) const { return !(*this == o); }

    bool operator<(const SparseTileCoord& o) const
    {
        if (x != o.x) {
            return x < o.x;
        }
        if (y != o.y) {
            return y < o.y;
        }

        return z < o.z;
    }
};

static_assert(sizeof(SparseTileCoord) == 3 * sizeof(std::int32_t), "tile coordinates upload as packed int32 triples");

struct SparseTileCoordHash {
    std::size_t operator()(const SparseTileCoord& c) const noexcept
    {
        std::uint64_t h = static_cast<std::uint32_t>(c.x) * 0x9E3779B97F4A7C15ull;
        h ^= static_cast<std::uint32_t>(c.y) * 0xC2B2AE3D27D4EB4Full + (h << 6) + (h >> 2);
        h ^= static_cast<std::uint32_t>(c.z) * 0x165667B19E3779F9ull + (h << 6) + (h >> 2);

        return static_cast<std::size_t>(h);
    }
};

inline bool
sparseTileCoordRepresentable(std::int64_t t)
{
    return t >= kSparseTileCoordMin && t <= kSparseTileCoordMax;
}

inline SparseTileCoord
sparseTileOfVoxel(int i,
                  int j,
                  int k)
{
    return { i >> kSparseTileLog2, j >> kSparseTileLog2, k >> kSparseTileLog2 };
}

inline int
sparseTileVoxelOffset(int x,
                      int y,
                      int z)
{
    return (x << 6) | (y << 3) | z;
}

inline int
sparseTileNeighbourIndex(int dx,
                         int dy,
                         int dz)
{
    return (dx + 1) * 9 + (dy + 1) * 3 + (dz + 1);
}

/**
 * @brief The active tile set: sorted coordinates, a coordinate-to-slot map and a neighbour table.
 * neighbours() holds 27 int32 per slot, indexed by sparseTileNeighbourIndex(dx, dy, dz) for
 * dx, dy, dz in {-1, 0, 1}; entry 13 is the slot itself and inactive neighbours are -1.
 **/
class SparseTileTopology {
public:
    /**
     * @brief Replaces the active set; duplicates are ignored. Throws std::invalid_argument, leaving
     * the set unchanged, when a coordinate lies outside [kSparseTileCoordMin, kSparseTileCoordMax].
     **/
    void assign(std::vector<SparseTileCoord> coords);

    void clear();

    /**
     * @brief Unique within the process to each assign(); 0 for a topology never assigned or
     * cleared since. Equal identities mean the same tiles in the same slots.
     **/
    std::uint64_t identity() const { return _identity; }

    std::size_t tileCount() const { return _coords.size(); }

    bool empty() const { return _coords.empty(); }

    /** @brief The slot of @p c, or -1 when it is inactive. */
    std::int32_t slotOf(const SparseTileCoord& c) const;

    const SparseTileCoord& coordOf(std::int32_t slot) const { return _coords[static_cast<std::size_t>(slot)]; }

    /** @brief Slot-ordered and sorted ascending; packed int32 triples. */
    const std::vector<SparseTileCoord>& coords() const { return _coords; }

    const std::vector<std::int32_t>& neighbours() const { return _neighbours; }

    std::int32_t neighbour(std::int32_t slot,
                           int dx,
                           int dy,
                           int dz) const
    {
        return _neighbours[static_cast<std::size_t>(slot) * kSparseTileNeighbourCount + sparseTileNeighbourIndex(dx, dy, dz)];
    }

private:
    std::vector<SparseTileCoord> _coords;
    std::unordered_map<SparseTileCoord, std::int32_t, SparseTileCoordHash> _slots;
    std::vector<std::int32_t> _neighbours;
    std::uint64_t _identity = 0;
};

enum class SparseTileInterpolation {
    eTrilinear,
    eMonotoneCubic,
};

typedef std::array<double, 3> SparseTileVec3d;
typedef std::array<float, 3> SparseTileVec3f;

class SparseTileField {
public:
    /**
     * @brief Which lattices the field keeps. Without the velocity lattice no velocity tile is ever
     * active, so velocity reads return the background and velocity writes change nothing.
     **/
    enum class Lattices {
        eScalarAndVelocity,
        eScalarOnly,
    };

    /**
     * @brief @p origin is the world position of the centre of index voxel (0, 0, 0). Throws
     * std::invalid_argument unless voxelSize and velocityVoxelScale are positive and finite.
     **/
    SparseTileField(double voxelSize,
                    const SparseTileVec3d& origin,
                    double velocityVoxelScale = 1.,
                    Lattices lattices = Lattices::eScalarAndVelocity);

    Lattices lattices() const { return _lattices; }

    bool hasVelocityLattice() const { return _lattices == Lattices::eScalarAndVelocity; }

    double voxelSize() const { return _voxelSize; }

    const SparseTileVec3d& origin() const { return _origin; }

    double velocityVoxelScale() const { return _velocityScale; }

    double velocityVoxelSize() const { return _voxelSize * _velocityScale; }

    // Fields. Adding a field to a populated field fills its active tiles with the background.
    // Names are unique per kind; adding an existing name throws std::invalid_argument.

    int addScalarField(const std::string& name,
                       float background);

    int addVectorField(const std::string& name,
                       const SparseTileVec3f& background);

    /**
     * @brief A vector field on the velocity lattice, staggered as the velocity is and stored as
     * three planar component arrays like it, with a background of 0 in every component. Without
     * the velocity lattice it holds no values.
     **/
    int addStaggeredField(const std::string& name);

    /** @brief -1 when there is no such field. */
    int scalarFieldIndex(const std::string& name) const;

    int vectorFieldIndex(const std::string& name) const;

    int staggeredFieldIndex(const std::string& name) const;

    int scalarFieldCount() const { return static_cast<int>(_scalars.size()); }

    int vectorFieldCount() const { return static_cast<int>(_vectors.size()); }

    int staggeredFieldCount() const { return static_cast<int>(_staggered.size()); }

    const std::string& scalarFieldName(int field) const { return _scalars[static_cast<std::size_t>(field)].name; }

    const std::string& vectorFieldName(int field) const { return _vectors[static_cast<std::size_t>(field)].name; }

    const std::string& staggeredFieldName(int field) const { return _staggered[static_cast<std::size_t>(field)].name; }

    float scalarBackground(int field) const { return _scalars[static_cast<std::size_t>(field)].background; }

    SparseTileVec3f vectorBackground(int field) const;

    SparseTileVec3f velocityBackground() const;

    /** @brief Changes what reads outside the active tiles return and what entering tiles start at; stored values are kept. */
    void setScalarBackground(int field,
                             float background);

    void setVectorBackground(int field,
                             const SparseTileVec3f& background);

    void setVelocityBackground(const SparseTileVec3f& background);

    // Topology. Tiles kept across a change keep their values in every field, tiles entering the
    // set take each field's background, tiles leaving it drop their values.

    const SparseTileTopology& topology() const { return _topology; }

    const SparseTileTopology& velocityTopology() const { return _velocityTopology; }

    std::size_t tileCount() const { return _topology.tileCount(); }

    std::size_t velocityTileCount() const { return _velocityTopology.tileCount(); }

    /**
     * @brief Throws std::invalid_argument, changing nothing, when a scalar tile or a velocity tile
     * it implies lies outside [kSparseTileCoordMin, kSparseTileCoordMax].
     **/
    void setActiveTiles(std::vector<SparseTileCoord> coords);

    void addTiles(const std::vector<SparseTileCoord>& coords);

    void removeTiles(const std::vector<SparseTileCoord>& coords);

    void clearTiles();

    bool isTileActive(const SparseTileCoord& c) const { return _topology.slotOf(c) >= 0; }

    /**
     * @brief Per current slot, the slot that tile had before the last topology change, or -1 when
     * it entered the active set then.
     **/
    const std::vector<std::int32_t>& previousSlots() const { return _previousSlots; }

    /** @brief As previousSlots(), with -1 also for a velocity face tile that became a core tile. */
    const std::vector<std::int32_t>& velocityPreviousSlots() const { return _velocityPreviousSlots; }

    /** @brief Per velocity slot, 1 for a core tile and 0 for a face tile. */
    const std::vector<std::uint8_t>& velocityCoreTiles() const { return _velocityCore; }

    // Storage: slot-ordered contiguous arrays (tileCount() * 512 floats per scalar field,
    // tileCount() * 512 * 3 per vector field, velocityTileCount() * 512 per velocity component and
    // per staggered field component).

    float* scalarData(int field) { return _scalars[static_cast<std::size_t>(field)].data.data(); }

    const float* scalarData(int field) const { return _scalars[static_cast<std::size_t>(field)].data.data(); }

    float* vectorData(int field) { return _vectors[static_cast<std::size_t>(field)].data.data(); }

    const float* vectorData(int field) const { return _vectors[static_cast<std::size_t>(field)].data.data(); }

    float* velocityData(int axis) { return _velocity[static_cast<std::size_t>(axis)].data(); }

    const float* velocityData(int axis) const { return _velocity[static_cast<std::size_t>(axis)].data(); }

    float* staggeredData(int field,
                         int axis)
    {
        return _staggered[static_cast<std::size_t>(field)].data[static_cast<std::size_t>(axis)].data();
    }

    const float* staggeredData(int field,
                               int axis) const
    {
        return _staggered[static_cast<std::size_t>(field)].data[static_cast<std::size_t>(axis)].data();
    }

    /** @brief Bytes held by every field and table, for budgeting a device mirror. */
    std::size_t byteSize() const;

    // Voxel access in index space. Reads outside the active tiles return the background; writes
    // there return false and change nothing.

    float scalarValue(int field,
                      int i,
                      int j,
                      int k) const;

    bool setScalarValue(int field,
                        int i,
                        int j,
                        int k,
                        float value);

    SparseTileVec3f vectorValue(int field,
                                int i,
                                int j,
                                int k) const;

    bool setVectorValue(int field,
                        int i,
                        int j,
                        int k,
                        const SparseTileVec3f& value);

    /** @brief The @p axis component stored on the lower @p axis face of velocity voxel (i, j, k). */
    float velocityValue(int axis,
                        int i,
                        int j,
                        int k) const;

    bool setVelocityValue(int axis,
                          int i,
                          int j,
                          int k,
                          float value);

    // Transforms.

    SparseTileVec3d worldToIndex(const SparseTileVec3d& world) const;

    SparseTileVec3d indexToWorld(const SparseTileVec3d& index) const;

    /** @brief Continuous velocity voxel index, voxel centres on integers. */
    SparseTileVec3d worldToVelocityIndex(const SparseTileVec3d& world) const;

    SparseTileVec3d velocityIndexToWorld(const SparseTileVec3d& index) const;

    /** @brief World position of the @p axis velocity sample stored at velocity voxel (i, j, k). */
    SparseTileVec3d velocityFaceToWorld(int axis,
                                        int i,
                                        int j,
                                        int k) const;

    // Sampling. Positions outside the active tiles, and stencil taps there, read the background;
    // that includes every position past the representable tiles and non-finite positions.

    float sampleScalar(int field,
                       const SparseTileVec3d& world,
                       SparseTileInterpolation interp = SparseTileInterpolation::eTrilinear) const;

    float sampleScalarIndex(int field,
                            const SparseTileVec3d& index,
                            SparseTileInterpolation interp = SparseTileInterpolation::eTrilinear) const;

    SparseTileVec3f sampleVector(int field,
                                 const SparseTileVec3d& world,
                                 SparseTileInterpolation interp = SparseTileInterpolation::eTrilinear) const;

    /** @brief Interpolates each staggered component on its own face lattice. */
    SparseTileVec3f sampleVelocity(const SparseTileVec3d& world,
                                   SparseTileInterpolation interp = SparseTileInterpolation::eTrilinear) const;

    /** @brief sampleVelocity() at a continuous velocity voxel index, as worldToVelocityIndex() gives. */
    SparseTileVec3f sampleVelocityIndex(const SparseTileVec3d& index,
                                        SparseTileInterpolation interp = SparseTileInterpolation::eTrilinear) const;

    // Iteration. Bodies run concurrently on the global thread pool, within the calling task's
    // thread budget; each call must only write its own slot for results to be thread-count
    // independent. Returns once every call has returned and rethrows the first exception thrown.

    void forEachTile(const std::function<void(std::int32_t slot)>& body) const;

    void forEachVelocityTile(const std::function<void(std::int32_t slot)>& body) const;

private:
    struct ScalarField {
        std::string name;
        float background;
        std::vector<float> data;
    };

    struct VectorField {
        std::string name;
        SparseTileVec3f background;
        std::vector<float> data;
    };

    struct StaggeredField {
        std::string name;
        std::array<std::vector<float>, 3> data;
    };

    float sampleLattice(const SparseTileTopology& topology,
                        const float* data,
                        int stride,
                        int component,
                        float background,
                        const SparseTileVec3d& index,
                        SparseTileInterpolation interp) const;

    /** @brief Fills @p core with the core velocity tiles of @p scalar and @p face with the face tiles. */
    void velocityCoordsOf(const SparseTileTopology& scalar,
                          std::vector<SparseTileCoord>& core,
                          std::vector<SparseTileCoord>& face) const;

    void assignVelocityTopology(std::vector<SparseTileCoord> core,
                                std::vector<SparseTileCoord> face);

    double _voxelSize;
    SparseTileVec3d _origin;
    double _velocityScale;
    Lattices _lattices;
    SparseTileTopology _topology;
    SparseTileTopology _velocityTopology;
    std::vector<std::int32_t> _previousSlots;
    std::vector<std::int32_t> _velocityPreviousSlots;
    std::vector<std::uint8_t> _velocityCore;
    std::vector<ScalarField> _scalars;
    std::vector<VectorField> _vectors;
    std::vector<StaggeredField> _staggered;
    std::array<std::vector<float>, 3> _velocity;
    SparseTileVec3f _velocityBackground;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Sparse_SparseTileField_h
