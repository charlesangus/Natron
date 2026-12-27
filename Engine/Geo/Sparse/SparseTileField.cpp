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

#include "SparseTileField.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <unordered_set>
#include <utility>

#include "Engine/Geo/GeoPage.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::size_t kTileVoxels = static_cast<std::size_t>(kSparseTileVoxels);
constexpr int kTileMask = kSparseTileDim - 1;
// A stencil reaches at most one tile either side of its cell's tile, so a cell in a tile further out
// than this reads no representable tile. Exact in float as well, for the device sampler.
constexpr double kStencilTileLimit = 268435456. + 32.;
constexpr std::size_t kMinParallelTiles = 2;

std::atomic<std::uint64_t> gNextTopologyIdentity { 1 };

std::vector<std::int32_t>
previousSlotsOf(const SparseTileTopology& before,
                const SparseTileTopology& after)
{
    std::vector<std::int32_t> prev(after.tileCount());
    geoParallelFor(after.tileCount(), [&](std::size_t s) { prev[s] = before.slotOf(after.coords()[s]); }, 256);

    return prev;
}

void
remapSlots(std::vector<float>& data,
           const std::vector<std::int32_t>& prev,
           std::size_t stride,
           const float* background)
{
    const std::size_t tileFloats = kTileVoxels * stride;
    std::vector<float> out(prev.size() * tileFloats);
    geoParallelFor(prev.size(), [&](std::size_t s) {
        float* dst = out.data() + s * tileFloats;
        if (prev[s] >= 0) {
            std::memcpy(dst, data.data() + static_cast<std::size_t>(prev[s]) * tileFloats, tileFloats * sizeof(float));
            return;
        }
        for (std::size_t v = 0; v < kTileVoxels; ++v) {
            for (std::size_t c = 0; c < stride; ++c) {
                dst[v * stride + c] = background[c];
            }
        } }, kMinParallelTiles);
    data = std::move(out);
}

void
fill(std::vector<float>& data,
     std::size_t tiles,
     std::size_t stride,
     const float* background)
{
    data.resize(tiles * kTileVoxels * stride);
    for (std::size_t v = 0; v < tiles * kTileVoxels; ++v) {
        for (std::size_t c = 0; c < stride; ++c) {
            data[v * stride + c] = background[c];
        }
    }
}

// Fritsch-Carlson: slopes that disagree in sign with the central secant are zeroed, then both are
// scaled onto the circle d1^2 + d2^2 = 9 delta^2 when outside it, which keeps the Hermite curve
// monotone and so inside [f1, f2]. sparse_tiles.slang repeats it operation for operation.
double
monotoneCubic(double f0,
              double f1,
              double f2,
              double f3,
              double t)
{
    const double delta = f2 - f1;
    double d1 = (f2 - f0) * 0.5;
    double d2 = (f3 - f1) * 0.5;
    if (d1 * delta <= 0.) {
        d1 = 0.;
    }
    if (d2 * delta <= 0.) {
        d2 = 0.;
    }
    const double norm2 = d1 * d1 + d2 * d2;
    const double limit2 = 9. * delta * delta;
    if (norm2 > limit2) {
        const double scale = 3. * std::fabs(delta) / std::sqrt(norm2);
        d1 *= scale;
        d2 *= scale;
    }
    const double a3 = d1 + d2 - 2. * delta;
    const double a2 = 3. * delta - 2. * d1 - d2;

    return ((a3 * t + a2) * t + d1) * t + f1;
}

double
lerp(double a,
     double b,
     double t)
{
    return a + (b - a) * t;
}

bool
validScale(double v)
{
    return std::isfinite(v) && v > 0.;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// SparseTileTopology

void
SparseTileTopology::assign(std::vector<SparseTileCoord> coords)
{
    for (const SparseTileCoord& c : coords) {
        if (!sparseTileCoordRepresentable(c.x) || !sparseTileCoordRepresentable(c.y) || !sparseTileCoordRepresentable(c.z)) {
            throw std::invalid_argument("SparseTileTopology: tile (" + std::to_string(c.x) + ", " + std::to_string(c.y) + ", " + std::to_string(c.z)
                                        + ") lies outside the tile coordinates whose voxel indices fit 32 bits");
        }
    }
    std::sort(coords.begin(), coords.end());
    coords.erase(std::unique(coords.begin(), coords.end()), coords.end());
    _coords = std::move(coords);

    _slots.clear();
    _slots.reserve(_coords.size());
    for (std::size_t s = 0; s < _coords.size(); ++s) {
        _slots.emplace(_coords[s], static_cast<std::int32_t>(s));
    }

    _neighbours.assign(_coords.size() * kSparseTileNeighbourCount, -1);
    geoParallelFor(_coords.size(), [this](std::size_t s) {
        const SparseTileCoord c = _coords[s];
        std::int32_t* row = _neighbours.data() + s * kSparseTileNeighbourCount;
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -1; dz <= 1; ++dz) {
                    row[sparseTileNeighbourIndex(dx, dy, dz)] = slotOf({ c.x + dx, c.y + dy, c.z + dz });
                }
            }
        } }, 256);
    _identity = gNextTopologyIdentity.fetch_add(1, std::memory_order_relaxed);
}

void
SparseTileTopology::clear()
{
    _coords.clear();
    _slots.clear();
    _neighbours.clear();
    _identity = 0;
}

std::int32_t
SparseTileTopology::slotOf(const SparseTileCoord& c) const
{
    const auto it = _slots.find(c);

    return it == _slots.end() ? -1 : it->second;
}

// ---------------------------------------------------------------------------------------------
// SparseTileField

SparseTileField::SparseTileField(double voxelSize,
                                 const SparseTileVec3d& origin,
                                 double velocityVoxelScale,
                                 Lattices lattices)
    : _voxelSize(voxelSize)
    , _origin(origin)
    , _velocityScale(velocityVoxelScale)
    , _lattices(lattices)
    , _velocityBackground { 0.f, 0.f, 0.f }
{
    if (!validScale(voxelSize) || !validScale(velocityVoxelScale)) {
        throw std::invalid_argument("SparseTileField: voxel size and velocity voxel scale must be positive");
    }
    if (!std::isfinite(origin[0]) || !std::isfinite(origin[1]) || !std::isfinite(origin[2])) {
        throw std::invalid_argument("SparseTileField: origin must be finite");
    }
}

int
SparseTileField::addScalarField(const std::string& name,
                                float background)
{
    if (scalarFieldIndex(name) >= 0) {
        throw std::invalid_argument("SparseTileField: duplicate scalar field " + name);
    }
    ScalarField f { name, background, {} };
    fill(f.data, tileCount(), 1, &background);
    _scalars.push_back(std::move(f));

    return scalarFieldCount() - 1;
}

int
SparseTileField::addVectorField(const std::string& name,
                                const SparseTileVec3f& background)
{
    if (vectorFieldIndex(name) >= 0) {
        throw std::invalid_argument("SparseTileField: duplicate vector field " + name);
    }
    VectorField f { name, background, {} };
    fill(f.data, tileCount(), 3, background.data());
    _vectors.push_back(std::move(f));

    return vectorFieldCount() - 1;
}

int
SparseTileField::addStaggeredField(const std::string& name)
{
    if (staggeredFieldIndex(name) >= 0) {
        throw std::invalid_argument("SparseTileField: duplicate staggered field " + name);
    }
    StaggeredField f;
    f.name = name;
    for (std::vector<float>& component : f.data) {
        component.assign(velocityTileCount() * kTileVoxels, 0.f);
    }
    _staggered.push_back(std::move(f));

    return staggeredFieldCount() - 1;
}

int
SparseTileField::scalarFieldIndex(const std::string& name) const
{
    for (std::size_t f = 0; f < _scalars.size(); ++f) {
        if (_scalars[f].name == name) {
            return static_cast<int>(f);
        }
    }

    return -1;
}

int
SparseTileField::vectorFieldIndex(const std::string& name) const
{
    for (std::size_t f = 0; f < _vectors.size(); ++f) {
        if (_vectors[f].name == name) {
            return static_cast<int>(f);
        }
    }

    return -1;
}

int
SparseTileField::staggeredFieldIndex(const std::string& name) const
{
    for (std::size_t f = 0; f < _staggered.size(); ++f) {
        if (_staggered[f].name == name) {
            return static_cast<int>(f);
        }
    }

    return -1;
}

SparseTileVec3f
SparseTileField::vectorBackground(int field) const
{
    return _vectors[static_cast<std::size_t>(field)].background;
}

SparseTileVec3f
SparseTileField::velocityBackground() const
{
    return _velocityBackground;
}

void
SparseTileField::setScalarBackground(int field,
                                     float background)
{
    _scalars[static_cast<std::size_t>(field)].background = background;
}

void
SparseTileField::setVectorBackground(int field,
                                     const SparseTileVec3f& background)
{
    _vectors[static_cast<std::size_t>(field)].background = background;
}

void
SparseTileField::setVelocityBackground(const SparseTileVec3f& background)
{
    _velocityBackground = background;
}

void
SparseTileField::setActiveTiles(std::vector<SparseTileCoord> coords)
{
    SparseTileTopology next;
    next.assign(std::move(coords));
    std::vector<SparseTileCoord> velocityCore;
    std::vector<SparseTileCoord> velocityFace;
    if (hasVelocityLattice()) {
        velocityCoordsOf(next, velocityCore, velocityFace);
    }

    SparseTileTopology before = std::move(_topology);
    _topology = std::move(next);
    _previousSlots = previousSlotsOf(before, _topology);

    for (ScalarField& f : _scalars) {
        remapSlots(f.data, _previousSlots, 1, &f.background);
    }
    for (VectorField& f : _vectors) {
        remapSlots(f.data, _previousSlots, 3, f.background.data());
    }
    if (hasVelocityLattice()) {
        assignVelocityTopology(std::move(velocityCore), std::move(velocityFace));
    }
}

void
SparseTileField::addTiles(const std::vector<SparseTileCoord>& coords)
{
    std::vector<SparseTileCoord> all = _topology.coords();
    all.insert(all.end(), coords.begin(), coords.end());
    setActiveTiles(std::move(all));
}

void
SparseTileField::removeTiles(const std::vector<SparseTileCoord>& coords)
{
    const std::unordered_set<SparseTileCoord, SparseTileCoordHash> drop(coords.begin(), coords.end());
    std::vector<SparseTileCoord> kept;
    kept.reserve(_topology.tileCount());
    for (const SparseTileCoord& c : _topology.coords()) {
        if (!drop.count(c)) {
            kept.push_back(c);
        }
    }
    setActiveTiles(std::move(kept));
}

void
SparseTileField::clearTiles()
{
    setActiveTiles({});
}

void
SparseTileField::velocityCoordsOf(const SparseTileTopology& scalar,
                                  std::vector<SparseTileCoord>& core,
                                  std::vector<SparseTileCoord>& face) const
{
    // In velocity tile units, scalar tile t spans [t / s, (t + 1) / s). The tolerance keeps
    // tiles that only touch a face out of the set when the ratio rounds. faceTile is the tile of
    // the voxel just past the last overlapping one, which holds that voxel's upper face; its
    // tolerance must stay below a voxel at 2^31 voxels.
    const double s = _velocityScale;
    const auto range = [s](std::int32_t t, std::int32_t& lo, std::int32_t& hi, std::int64_t& faceTile) {
        const double a = t / s;
        const double b = (t + 1.) / s;
        const double tol = 1e-9 * std::max(1., std::max(std::fabs(a), std::fabs(b)));
        const double l = std::floor(a + tol);
        const double h = std::max(l, std::ceil(b - tol) - 1.);
        if (!(l >= kSparseTileCoordMin && h <= kSparseTileCoordMax)) {
            throw std::invalid_argument("SparseTileField: scalar tile " + std::to_string(t)
                                        + " needs velocity tiles outside the tile coordinates whose voxel indices fit 32 bits");
        }
        lo = static_cast<std::int32_t>(l);
        hi = static_cast<std::int32_t>(h);
        const double voxels = b * kSparseTileDim;
        const double faceVoxel = std::ceil(voxels - 1e-12 * std::max(1., std::fabs(voxels)));
        faceTile = static_cast<std::int64_t>(std::max(h, std::floor(faceVoxel / kSparseTileDim)));
    };

    core.clear();
    face.clear();
    core.reserve(scalar.tileCount());
    for (const SparseTileCoord& c : scalar.coords()) {
        std::int32_t lo[3], hi[3];
        std::int64_t faceTile[3];
        range(c.x, lo[0], hi[0], faceTile[0]);
        range(c.y, lo[1], hi[1], faceTile[1]);
        range(c.z, lo[2], hi[2], faceTile[2]);
        for (std::int32_t x = lo[0]; x <= hi[0]; ++x) {
            for (std::int32_t y = lo[1]; y <= hi[1]; ++y) {
                for (std::int32_t z = lo[2]; z <= hi[2]; ++z) {
                    core.push_back({ x, y, z });
                }
            }
        }
        for (int axis = 0; axis < 3; ++axis) {
            if (faceTile[axis] <= hi[axis] || faceTile[axis] > kSparseTileCoordMax) {
                continue;
            }
            std::int32_t from[3] = { lo[0], lo[1], lo[2] };
            std::int32_t to[3] = { hi[0], hi[1], hi[2] };
            from[axis] = to[axis] = static_cast<std::int32_t>(faceTile[axis]);
            for (std::int32_t x = from[0]; x <= to[0]; ++x) {
                for (std::int32_t y = from[1]; y <= to[1]; ++y) {
                    for (std::int32_t z = from[2]; z <= to[2]; ++z) {
                        face.push_back({ x, y, z });
                    }
                }
            }
        }
    }
}

void
SparseTileField::assignVelocityTopology(std::vector<SparseTileCoord> core,
                                        std::vector<SparseTileCoord> face)
{
    std::sort(core.begin(), core.end());
    core.erase(std::unique(core.begin(), core.end()), core.end());
    std::vector<SparseTileCoord> all = core;
    all.insert(all.end(), face.begin(), face.end());

    SparseTileTopology next;
    next.assign(std::move(all));
    std::vector<std::uint8_t> isCore(next.tileCount());
    for (std::size_t slot = 0; slot < next.tileCount(); ++slot) {
        isCore[slot] = std::binary_search(core.begin(), core.end(), next.coords()[slot]) ? 1 : 0;
    }

    SparseTileTopology before = std::move(_velocityTopology);
    _velocityTopology = std::move(next);
    _velocityPreviousSlots = previousSlotsOf(before, _velocityTopology);
    for (std::size_t slot = 0; slot < isCore.size(); ++slot) {
        const std::int32_t prev = _velocityPreviousSlots[slot];
        if (prev >= 0 && isCore[slot] && !_velocityCore[static_cast<std::size_t>(prev)]) {
            _velocityPreviousSlots[slot] = -1;
        }
    }
    _velocityCore = std::move(isCore);
    for (int a = 0; a < 3; ++a) {
        remapSlots(_velocity[static_cast<std::size_t>(a)], _velocityPreviousSlots, 1, &_velocityBackground[static_cast<std::size_t>(a)]);
    }
    const float zero = 0.f;
    for (StaggeredField& f : _staggered) {
        for (std::vector<float>& component : f.data) {
            remapSlots(component, _velocityPreviousSlots, 1, &zero);
        }
    }
}

std::size_t
SparseTileField::byteSize() const
{
    std::size_t floats = 0;
    for (const ScalarField& f : _scalars) {
        floats += f.data.size();
    }
    for (const VectorField& f : _vectors) {
        floats += f.data.size();
    }
    for (const std::vector<float>& v : _velocity) {
        floats += v.size();
    }
    for (const StaggeredField& f : _staggered) {
        for (const std::vector<float>& component : f.data) {
            floats += component.size();
        }
    }
    const std::size_t tables = (_topology.coords().size() + _velocityTopology.coords().size()) * sizeof(SparseTileCoord)
        + (_topology.neighbours().size() + _velocityTopology.neighbours().size()) * sizeof(std::int32_t) + _velocityCore.size();

    return floats * sizeof(float) + tables;
}

float
SparseTileField::scalarValue(int field,
                             int i,
                             int j,
                             int k) const
{
    const ScalarField& f = _scalars[static_cast<std::size_t>(field)];
    const std::int32_t slot = _topology.slotOf(sparseTileOfVoxel(i, j, k));
    if (slot < 0) {
        return f.background;
    }

    return f.data[static_cast<std::size_t>(slot) * kTileVoxels + sparseTileVoxelOffset(i & kTileMask, j & kTileMask, k & kTileMask)];
}

bool
SparseTileField::setScalarValue(int field,
                                int i,
                                int j,
                                int k,
                                float value)
{
    const std::int32_t slot = _topology.slotOf(sparseTileOfVoxel(i, j, k));
    if (slot < 0) {
        return false;
    }
    _scalars[static_cast<std::size_t>(field)].data[static_cast<std::size_t>(slot) * kTileVoxels + sparseTileVoxelOffset(i & kTileMask, j & kTileMask, k & kTileMask)] = value;

    return true;
}

SparseTileVec3f
SparseTileField::vectorValue(int field,
                             int i,
                             int j,
                             int k) const
{
    const VectorField& f = _vectors[static_cast<std::size_t>(field)];
    const std::int32_t slot = _topology.slotOf(sparseTileOfVoxel(i, j, k));
    if (slot < 0) {
        return f.background;
    }
    const float* v = f.data.data() + (static_cast<std::size_t>(slot) * kTileVoxels + sparseTileVoxelOffset(i & kTileMask, j & kTileMask, k & kTileMask)) * 3;

    return { v[0], v[1], v[2] };
}

bool
SparseTileField::setVectorValue(int field,
                                int i,
                                int j,
                                int k,
                                const SparseTileVec3f& value)
{
    const std::int32_t slot = _topology.slotOf(sparseTileOfVoxel(i, j, k));
    if (slot < 0) {
        return false;
    }
    float* v = _vectors[static_cast<std::size_t>(field)].data.data() + (static_cast<std::size_t>(slot) * kTileVoxels + sparseTileVoxelOffset(i & kTileMask, j & kTileMask, k & kTileMask)) * 3;
    v[0] = value[0];
    v[1] = value[1];
    v[2] = value[2];

    return true;
}

float
SparseTileField::velocityValue(int axis,
                               int i,
                               int j,
                               int k) const
{
    const std::int32_t slot = _velocityTopology.slotOf(sparseTileOfVoxel(i, j, k));
    if (slot < 0) {
        return _velocityBackground[static_cast<std::size_t>(axis)];
    }

    return _velocity[static_cast<std::size_t>(axis)][static_cast<std::size_t>(slot) * kTileVoxels + sparseTileVoxelOffset(i & kTileMask, j & kTileMask, k & kTileMask)];
}

bool
SparseTileField::setVelocityValue(int axis,
                                  int i,
                                  int j,
                                  int k,
                                  float value)
{
    const std::int32_t slot = _velocityTopology.slotOf(sparseTileOfVoxel(i, j, k));
    if (slot < 0) {
        return false;
    }
    _velocity[static_cast<std::size_t>(axis)][static_cast<std::size_t>(slot) * kTileVoxels + sparseTileVoxelOffset(i & kTileMask, j & kTileMask, k & kTileMask)] = value;

    return true;
}

SparseTileVec3d
SparseTileField::worldToIndex(const SparseTileVec3d& world) const
{
    return { (world[0] - _origin[0]) / _voxelSize, (world[1] - _origin[1]) / _voxelSize, (world[2] - _origin[2]) / _voxelSize };
}

SparseTileVec3d
SparseTileField::indexToWorld(const SparseTileVec3d& index) const
{
    return { _origin[0] + index[0] * _voxelSize, _origin[1] + index[1] * _voxelSize, _origin[2] + index[2] * _voxelSize };
}

SparseTileVec3d
SparseTileField::worldToVelocityIndex(const SparseTileVec3d& world) const
{
    const double h = _voxelSize;
    const double hv = velocityVoxelSize();
    SparseTileVec3d q;
    for (int a = 0; a < 3; ++a) {
        q[a] = (world[a] - _origin[a] + 0.5 * h) / hv - 0.5;
    }

    return q;
}

SparseTileVec3d
SparseTileField::velocityIndexToWorld(const SparseTileVec3d& index) const
{
    const double h = _voxelSize;
    const double hv = velocityVoxelSize();
    SparseTileVec3d p;
    for (int a = 0; a < 3; ++a) {
        p[a] = _origin[a] - 0.5 * h + (index[a] + 0.5) * hv;
    }

    return p;
}

SparseTileVec3d
SparseTileField::velocityFaceToWorld(int axis,
                                     int i,
                                     int j,
                                     int k) const
{
    SparseTileVec3d q { double(i), double(j), double(k) };
    q[static_cast<std::size_t>(axis)] -= 0.5;

    return velocityIndexToWorld(q);
}

float
SparseTileField::sampleLattice(const SparseTileTopology& topology,
                               const float* data,
                               int stride,
                               int component,
                               float background,
                               const SparseTileVec3d& index,
                               SparseTileInterpolation interp) const
{
    if (topology.empty()) {
        return background;
    }

    // Each axis works on the tile of the stencil's first tap and that tap's offset in it, so no
    // voxel index is formed and positions near the int32 voxel limits need no special case.
    const bool cubic = interp == SparseTileInterpolation::eMonotoneCubic;
    const int taps = cubic ? 4 : 2;
    std::int32_t baseTileAxis[3];
    int local[3];
    double t[3];
    for (int a = 0; a < 3; ++a) {
        const double fl = std::floor(index[a]);
        const double tile = std::floor(fl / kSparseTileDim);
        if (!(std::fabs(tile) <= kStencilTileLimit)) {
            return background;
        }
        baseTileAxis[a] = static_cast<std::int32_t>(tile);
        local[a] = static_cast<int>(fl - tile * kSparseTileDim) - (cubic ? 1 : 0);
        if (local[a] < 0) {
            local[a] += kSparseTileDim;
            --baseTileAxis[a];
        }
        t[a] = index[a] - fl;
    }

    // A stencil spans at most four voxels, so it touches at most two tiles per axis.
    const SparseTileCoord baseTile { baseTileAxis[0], baseTileAxis[1], baseTileAxis[2] };
    bool spill[3];
    for (int a = 0; a < 3; ++a) {
        spill[a] = local[a] + taps > kSparseTileDim;
    }
    std::int32_t cornerSlots[2][2][2];
    const std::int32_t baseSlot = topology.slotOf(baseTile);
    for (int dx = 0; dx < 2; ++dx) {
        for (int dy = 0; dy < 2; ++dy) {
            for (int dz = 0; dz < 2; ++dz) {
                if ((dx && !spill[0]) || (dy && !spill[1]) || (dz && !spill[2])) {
                    cornerSlots[dx][dy][dz] = -1;
                } else if (baseSlot >= 0) {
                    cornerSlots[dx][dy][dz] = topology.neighbour(baseSlot, dx, dy, dz);
                } else {
                    cornerSlots[dx][dy][dz] = topology.slotOf({ baseTile.x + dx, baseTile.y + dy, baseTile.z + dz });
                }
            }
        }
    }

    double v[4][4][4];
    for (int x = 0; x < taps; ++x) {
        const int i = local[0] + x;
        const int di = i >> kSparseTileLog2;
        for (int y = 0; y < taps; ++y) {
            const int j = local[1] + y;
            const int dj = j >> kSparseTileLog2;
            for (int z = 0; z < taps; ++z) {
                const int k = local[2] + z;
                const int dk = k >> kSparseTileLog2;
                const std::int32_t slot = cornerSlots[di][dj][dk];
                if (slot < 0) {
                    v[x][y][z] = background;
                } else {
                    const std::size_t at = static_cast<std::size_t>(slot) * kTileVoxels + sparseTileVoxelOffset(i & kTileMask, j & kTileMask, k & kTileMask);
                    v[x][y][z] = data[at * static_cast<std::size_t>(stride) + static_cast<std::size_t>(component)];
                }
            }
        }
    }

    if (!cubic) {
        double yz[2];
        for (int x = 0; x < 2; ++x) {
            yz[x] = lerp(lerp(v[x][0][0], v[x][0][1], t[2]), lerp(v[x][1][0], v[x][1][1], t[2]), t[1]);
        }

        return static_cast<float>(lerp(yz[0], yz[1], t[0]));
    }

    double yz[4];
    for (int x = 0; x < 4; ++x) {
        double z[4];
        for (int y = 0; y < 4; ++y) {
            z[y] = monotoneCubic(v[x][y][0], v[x][y][1], v[x][y][2], v[x][y][3], t[2]);
        }
        yz[x] = monotoneCubic(z[0], z[1], z[2], z[3], t[1]);
    }

    return static_cast<float>(monotoneCubic(yz[0], yz[1], yz[2], yz[3], t[0]));
}

float
SparseTileField::sampleScalarIndex(int field,
                                   const SparseTileVec3d& index,
                                   SparseTileInterpolation interp) const
{
    const ScalarField& f = _scalars[static_cast<std::size_t>(field)];

    return sampleLattice(_topology, f.data.data(), 1, 0, f.background, index, interp);
}

float
SparseTileField::sampleScalar(int field,
                              const SparseTileVec3d& world,
                              SparseTileInterpolation interp) const
{
    return sampleScalarIndex(field, worldToIndex(world), interp);
}

SparseTileVec3f
SparseTileField::sampleVector(int field,
                              const SparseTileVec3d& world,
                              SparseTileInterpolation interp) const
{
    const VectorField& f = _vectors[static_cast<std::size_t>(field)];
    const SparseTileVec3d index = worldToIndex(world);
    SparseTileVec3f out;
    for (int c = 0; c < 3; ++c) {
        out[static_cast<std::size_t>(c)] = sampleLattice(_topology, f.data.data(), 3, c, f.background[static_cast<std::size_t>(c)], index, interp);
    }

    return out;
}

SparseTileVec3f
SparseTileField::sampleVelocity(const SparseTileVec3d& world,
                                SparseTileInterpolation interp) const
{
    return sampleVelocityIndex(worldToVelocityIndex(world), interp);
}

SparseTileVec3f
SparseTileField::sampleVelocityIndex(const SparseTileVec3d& q,
                                     SparseTileInterpolation interp) const
{
    SparseTileVec3f out;
    for (int a = 0; a < 3; ++a) {
        SparseTileVec3d lattice = q;
        lattice[static_cast<std::size_t>(a)] += 0.5;
        out[static_cast<std::size_t>(a)] = sampleLattice(_velocityTopology, _velocity[static_cast<std::size_t>(a)].data(), 1, 0, _velocityBackground[static_cast<std::size_t>(a)], lattice, interp);
    }

    return out;
}

void
SparseTileField::forEachTile(const std::function<void(std::int32_t slot)>& body) const
{
    geoParallelFor(_topology.tileCount(), [&body](std::size_t s) { body(static_cast<std::int32_t>(s)); }, kMinParallelTiles);
}

void
SparseTileField::forEachVelocityTile(const std::function<void(std::int32_t slot)>& body) const
{
    geoParallelFor(_velocityTopology.tileCount(), [&body](std::size_t s) { body(static_cast<std::int32_t>(s)); }, kMinParallelTiles);
}

NATRON_NAMESPACE_EXIT
