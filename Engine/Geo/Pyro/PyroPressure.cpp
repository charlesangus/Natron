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

#include "PyroPressure.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include "Engine/Geo/GeoPage.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr int kDim = kSparseTileDim;
constexpr int kMask = kSparseTileDim - 1;
constexpr std::size_t kVoxels = static_cast<std::size_t>(kSparseTileVoxels);
constexpr std::size_t kMinParallelTiles = 2;
constexpr std::uint8_t kVacuum = static_cast<std::uint8_t>(PyroCellType::eVacuum);
constexpr std::uint8_t kFluid = static_cast<std::uint8_t>(PyroCellType::eFluid);
constexpr std::uint8_t kSolid = static_cast<std::uint8_t>(PyroCellType::eSolid);

void
forEachSlot(std::size_t count,
            const std::function<void(std::size_t)>& body)
{
    geoParallelFor(count, body, kMinParallelTiles);
}

const std::int32_t*
neighbourRow(const SparseTileTopology& topology,
             std::size_t slot)
{
    return topology.neighbours().data() + slot * kSparseTileNeighbourCount;
}

// The cell at local (x, y, z), each in [-1, kDim], of the tile whose neighbour row is nb; -1 when
// its tile is inactive.
std::int64_t
cellAt(const std::int32_t* nb,
       int x,
       int y,
       int z)
{
    const std::int32_t s = nb[sparseTileNeighbourIndex(x >> kSparseTileLog2, y >> kSparseTileLog2, z >> kSparseTileLog2)];
    if (s < 0) {
        return -1;
    }

    return static_cast<std::int64_t>(s) * static_cast<std::int64_t>(kVoxels) + sparseTileVoxelOffset(x & kMask, y & kMask, z & kMask);
}

std::int64_t
floorDiv(std::int64_t a,
         std::int64_t b)
{
    const std::int64_t q = a / b;

    return (a % b != 0 && a < 0) ? q - 1 : q;
}

// Diagonal and the coupling to fluid neighbours of the operator row of fluid cell `self`.
void
operatorRow(const PyroMultigridLevel& level,
            const std::int32_t* nb,
            std::size_t self,
            int x,
            int y,
            int z,
            const float* v,
            float& diag,
            float& off)
{
    const float beta = level.coupling;
    const std::uint8_t* types = level.cellTypes.data();
    float d = level.diagonalShift;
    float o = 0.f;
    for (int a = 0; a < 3; ++a) {
        int q[3] = { x, y, z };
        const float lower = level.faceWeights[static_cast<std::size_t>(a)][self];
        if (lower > 0.f) {
            d += beta * lower;
            q[a] = (a == 0 ? x : (a == 1 ? y : z)) - 1;
            const std::int64_t n = cellAt(nb, q[0], q[1], q[2]);
            if (n >= 0 && types[n] == kFluid) {
                o += beta * lower * v[n];
            }
        }
        q[a] = (a == 0 ? x : (a == 1 ? y : z)) + 1;
        const std::int64_t u = cellAt(nb, q[0], q[1], q[2]);
        if (u >= 0) {
            const float upper = level.faceWeights[static_cast<std::size_t>(a)][static_cast<std::size_t>(u)];
            if (upper > 0.f) {
                d += beta * upper;
                if (types[u] == kFluid) {
                    o += beta * upper * v[u];
                }
            }
        }
    }
    diag = d;
    off = o;
}

double
sumWeightsAround(const PyroMultigridLevel& level,
                 const std::int32_t* nb,
                 std::size_t self,
                 int x,
                 int y,
                 int z)
{
    double sum = 0.;
    for (int a = 0; a < 3; ++a) {
        sum += level.faceWeights[static_cast<std::size_t>(a)][self];
        int q[3] = { x, y, z };
        ++q[a];
        const std::int64_t u = cellAt(nb, q[0], q[1], q[2]);
        if (u >= 0) {
            sum += level.faceWeights[static_cast<std::size_t>(a)][static_cast<std::size_t>(u)];
        }
    }

    return sum;
}

// Fills tileHasFluid and fluidCells, and checks that every non-vacuum cell's +x, +y and +z
// neighbours are in the tiles.
void
finishLevel(PyroMultigridLevel& level)
{
    const std::size_t tiles = level.topology.tileCount();
    level.tileHasFluid.assign(tiles, 0);
    std::vector<std::size_t> fluid(tiles, 0);
    std::vector<std::uint8_t> broken(tiles, 0);
    forEachSlot(tiles, [&](std::size_t slot) {
        const std::int32_t* nb = neighbourRow(level.topology, slot);
        const std::uint8_t* types = level.cellTypes.data() + slot * kVoxels;
        std::size_t count = 0;
        for (int x = 0; x < kDim; ++x) {
            for (int y = 0; y < kDim; ++y) {
                for (int z = 0; z < kDim; ++z) {
                    const std::uint8_t t = types[sparseTileVoxelOffset(x, y, z)];
                    if (t == kVacuum) {
                        continue;
                    }
                    if (t == kFluid) {
                        ++count;
                    }
                    if (cellAt(nb, x + 1, y, z) < 0 || cellAt(nb, x, y + 1, z) < 0 || cellAt(nb, x, y, z + 1) < 0) {
                        broken[slot] = 1;
                    }
                }
            }
        }
        fluid[slot] = count;
        level.tileHasFluid[slot] = count > 0 ? 1 : 0;
    });
    level.fluidCells = 0;
    for (std::size_t slot = 0; slot < tiles; ++slot) {
        if (broken[slot]) {
            throw std::invalid_argument("PyroMultigrid: a cell outside the vacuum has an inactive upper neighbour tile");
        }
        level.fluidCells += fluid[slot];
    }
}

double
dot(const PyroMultigridLevel& level,
    const float* a,
    const float* b)
{
    const std::size_t tiles = level.topology.tileCount();
    std::vector<double> partial(tiles, 0.);
    forEachSlot(tiles, [&](std::size_t slot) {
        if (!level.tileHasFluid[slot]) {
            return;
        }
        double s = 0.;
        for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
            s += static_cast<double>(a[i]) * static_cast<double>(b[i]);
        }
        partial[slot] = s;
    });
    double sum = 0.;
    for (double p : partial) {
        sum += p;
    }

    return sum;
}

double
maxAbs(const PyroMultigridLevel& level,
       const float* a)
{
    const std::size_t tiles = level.topology.tileCount();
    std::vector<double> partial(tiles, 0.);
    forEachSlot(tiles, [&](std::size_t slot) {
        if (!level.tileHasFluid[slot]) {
            return;
        }
        double m = 0.;
        for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
            if (level.cellTypes[i] == kFluid) {
                m = std::max(m, static_cast<double>(std::fabs(a[i])));
            }
        }
        partial[slot] = m;
    });
    double m = 0.;
    for (double p : partial) {
        m = std::max(m, p);
    }

    return m;
}

constexpr std::uint16_t kNoComponent = 0xffff;

std::uint16_t
findLocal(std::uint16_t* parent,
          std::uint16_t i)
{
    while (parent[i] != i) {
        parent[i] = parent[parent[i]];
        i = parent[i];
    }

    return i;
}

// The fluid cells of one tile split into the components connected inside it, numbered in the
// order of their first cell, whether each touches a Dirichlet face, and the faces that join one
// to a fluid cell of an upper neighbour tile as (component, that cell).
struct TileComponents {
    std::uint16_t count = 0;
    std::vector<std::uint8_t> dirichlet;
    std::vector<std::array<std::uint64_t, 2>> links;
};

TileComponents
tileComponents(const std::uint8_t* types,
               const std::array<const float*, 3>& weights,
               const std::int32_t* nb,
               std::size_t slot,
               std::uint16_t* labels)
{
    const std::size_t first = slot * kVoxels;
    const std::uint8_t* tileTypes = types + first;
    std::uint16_t parent[kVoxels];
    std::uint8_t touches[kVoxels] = {};
    std::vector<std::array<std::uint64_t, 2>> crossing;
    for (std::size_t off = 0; off < kVoxels; ++off) {
        parent[off] = tileTypes[off] == kFluid ? static_cast<std::uint16_t>(off) : kNoComponent;
    }
    constexpr int kStride[3] = { kDim * kDim, kDim, 1 };
    for (int x = 0; x < kDim; ++x) {
        for (int y = 0; y < kDim; ++y) {
            for (int z = 0; z < kDim; ++z) {
                const int self = sparseTileVoxelOffset(x, y, z);
                if (tileTypes[self] != kFluid) {
                    continue;
                }
                const int c[3] = { x, y, z };
                for (int a = 0; a < 3; ++a) {
                    const float* w = weights[static_cast<std::size_t>(a)] + first;
                    if (w[self] > 0.f) {
                        bool lowerFluid;
                        if (c[a] > 0) {
                            lowerFluid = tileTypes[self - kStride[a]] == kFluid;
                        } else {
                            int q[3] = { x, y, z };
                            --q[a];
                            const std::int64_t lower = cellAt(nb, q[0], q[1], q[2]);
                            lowerFluid = lower >= 0 && types[lower] == kFluid;
                        }
                        if (!lowerFluid) {
                            touches[self] = 1;
                        }
                    }
                    if (c[a] < kDim - 1) {
                        const int upper = self + kStride[a];
                        if (w[upper] <= 0.f) {
                            continue;
                        }
                        if (tileTypes[upper] != kFluid) {
                            touches[self] = 1;
                            continue;
                        }
                        const std::uint16_t ra = findLocal(parent, static_cast<std::uint16_t>(self));
                        const std::uint16_t rb = findLocal(parent, static_cast<std::uint16_t>(upper));
                        if (ra != rb) {
                            parent[std::max(ra, rb)] = std::min(ra, rb);
                        }
                        continue;
                    }
                    int q[3] = { x, y, z };
                    ++q[a];
                    const std::int64_t upper = cellAt(nb, q[0], q[1], q[2]);
                    if (upper < 0 || weights[static_cast<std::size_t>(a)][upper] <= 0.f) {
                        continue;
                    }
                    if (types[upper] != kFluid) {
                        touches[self] = 1;
                    } else {
                        crossing.push_back({ static_cast<std::uint64_t>(self), static_cast<std::uint64_t>(upper) });
                    }
                }
            }
        }
    }

    TileComponents out;
    std::uint16_t number[kVoxels];
    for (std::size_t off = 0; off < kVoxels; ++off) {
        if (parent[off] == kNoComponent) {
            continue;
        }
        const std::uint16_t root = findLocal(parent, static_cast<std::uint16_t>(off));
        if (root == off) {
            number[off] = out.count++;
            out.dirichlet.push_back(0);
        }
        labels[first + off] = number[root];
        out.dirichlet[number[root]] |= touches[off];
    }
    out.links.reserve(crossing.size());
    for (const std::array<std::uint64_t, 2>& link : crossing) {
        out.links.push_back({ labels[first + link[0]], link[1] });
    }

    return out;
}

// Joins the tile components through their links and numbers the joined regions with no
// Dirichlet face in the order of their lowest component; returns each component's region, or -1.
template <typename Id>
std::vector<std::int32_t>
floatingComponentRegions(const std::vector<TileComponents>& parts,
                         const std::vector<std::uint64_t>& base,
                         const std::uint16_t* labels)
{
    const std::uint64_t components = base.back();
    std::vector<Id> root(components);
    for (std::uint64_t c = 0; c < components; ++c) {
        root[c] = static_cast<Id>(c);
    }
    const auto find = [&root](Id i) {
        while (root[i] != i) {
            root[i] = root[root[i]];
            i = root[i];
        }

        return i;
    };
    for (std::size_t slot = 0; slot < parts.size(); ++slot) {
        for (const std::array<std::uint64_t, 2>& link : parts[slot].links) {
            const Id ra = find(static_cast<Id>(base[slot] + link[0]));
            const Id rb = find(static_cast<Id>(base[link[1] / kVoxels] + labels[link[1]]));
            if (ra != rb) {
                root[std::max(ra, rb)] = std::min(ra, rb);
            }
        }
    }
    std::vector<std::uint8_t> rootDirichlet(components, 0);
    for (std::size_t slot = 0; slot < parts.size(); ++slot) {
        for (std::uint16_t c = 0; c < parts[slot].count; ++c) {
            if (parts[slot].dirichlet[c]) {
                rootDirichlet[find(static_cast<Id>(base[slot] + c))] = 1;
            }
        }
    }
    // A root is the lowest component of its region, so it is numbered before its other components.
    std::vector<std::int32_t> region(components, -1);
    std::int32_t regions = 0;
    for (std::uint64_t c = 0; c < components; ++c) {
        const Id r = find(static_cast<Id>(c));
        if (rootDirichlet[r]) {
            continue;
        }
        if (r == c) {
            region[c] = regions++;
        } else {
            region[c] = region[r];
        }
    }

    return region;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// Walls

bool
PyroMultigridWalls::inside(std::int64_t i,
                           std::int64_t j,
                           std::int64_t k) const
{
    if (!enabled) {
        return true;
    }

    return i >= min[0] && i < max[0] && j >= min[1] && j < max[1] && k >= min[2] && k < max[2];
}

bool
PyroMultigridWalls::pastClosedSide(int level,
                                   std::int64_t i,
                                   std::int64_t j,
                                   std::int64_t k) const
{
    if (!enabled) {
        return false;
    }
    const std::int64_t width = std::int64_t(1) << level;
    const std::int64_t c[3] = { i, j, k };
    for (int a = 0; a < 3; ++a) {
        if (closed[static_cast<std::size_t>(2 * a)] && (c[a] + 1) * width <= min[static_cast<std::size_t>(a)]) {
            return true;
        }
        if (closed[static_cast<std::size_t>(2 * a + 1)] && c[a] * width >= max[static_cast<std::size_t>(a)]) {
            return true;
        }
    }

    return false;
}

// ---------------------------------------------------------------------------------------------
// Per-tile kernels

void
pyroMultigridSmoothTile(const PyroMultigridLevel& level,
                        std::int32_t slot,
                        int colour,
                        const float* b,
                        float* x)
{
    const std::size_t s = static_cast<std::size_t>(slot);
    if (!level.tileHasFluid[s]) {
        return;
    }
    const std::int32_t* nb = neighbourRow(level.topology, s);
    const std::size_t base = s * kVoxels;
    // Tile origins are multiples of 8, so a cell's colour is the parity of its local coordinates.
    for (int ix = 0; ix < kDim; ++ix) {
        for (int iy = 0; iy < kDim; ++iy) {
            for (int iz = ((ix + iy + colour) & 1); iz < kDim; iz += 2) {
                const std::size_t self = base + static_cast<std::size_t>(sparseTileVoxelOffset(ix, iy, iz));
                if (level.cellTypes[self] != kFluid) {
                    continue;
                }
                float diag, off;
                operatorRow(level, nb, self, ix, iy, iz, x, diag, off);
                if (diag > 0.f) {
                    x[self] = (b[self] + off) / diag;
                }
            }
        }
    }
}

void
pyroMultigridResidualTile(const PyroMultigridLevel& level,
                          std::int32_t slot,
                          const float* b,
                          const float* x,
                          float* r)
{
    const std::size_t s = static_cast<std::size_t>(slot);
    const std::size_t base = s * kVoxels;
    if (!level.tileHasFluid[s]) {
        std::fill(r + base, r + base + kVoxels, 0.f);

        return;
    }
    const std::int32_t* nb = neighbourRow(level.topology, s);
    for (int ix = 0; ix < kDim; ++ix) {
        for (int iy = 0; iy < kDim; ++iy) {
            for (int iz = 0; iz < kDim; ++iz) {
                const std::size_t self = base + static_cast<std::size_t>(sparseTileVoxelOffset(ix, iy, iz));
                if (level.cellTypes[self] != kFluid) {
                    r[self] = 0.f;
                    continue;
                }
                float diag, off;
                operatorRow(level, nb, self, ix, iy, iz, x, diag, off);
                r[self] = b[self] - (diag * x[self] - off);
            }
        }
    }
}

void
pyroMultigridRestrictTile(const PyroMultigridLevel& coarse,
                          const PyroMultigridLevel& fine,
                          std::int32_t slot,
                          const float* fineR,
                          float* coarseB)
{
    static const float kWeights[4] = { 1.f, 3.f, 3.f, 1.f };
    const std::size_t s = static_cast<std::size_t>(slot);
    const std::size_t base = s * kVoxels;
    std::fill(coarseB + base, coarseB + base + kVoxels, 0.f);
    if (!coarse.tileHasFluid[s]) {
        return;
    }
    for (int cx = 0; cx < kDim; ++cx) {
        for (int cy = 0; cy < kDim; ++cy) {
            for (int cz = 0; cz < kDim; ++cz) {
                const std::size_t self = base + static_cast<std::size_t>(sparseTileVoxelOffset(cx, cy, cz));
                if (coarse.cellTypes[self] != kFluid) {
                    continue;
                }
                const int child = ((cx >> 2) << 2) | ((cy >> 2) << 1) | (cz >> 2);
                const std::int32_t fineSlot = coarse.childSlots[s * 8 + static_cast<std::size_t>(child)];
                if (fineSlot < 0) {
                    continue;
                }
                const std::int32_t* nb = neighbourRow(fine.topology, static_cast<std::size_t>(fineSlot));
                const int fx = (2 * cx) & kMask;
                const int fy = (2 * cy) & kMask;
                const int fz = (2 * cz) & kMask;
                float sum = 0.f;
                for (int ox = 0; ox < 4; ++ox) {
                    for (int oy = 0; oy < 4; ++oy) {
                        const float wxy = kWeights[ox] * kWeights[oy];
                        for (int oz = 0; oz < 4; ++oz) {
                            const std::int64_t f = cellAt(nb, fx - 1 + ox, fy - 1 + oy, fz - 1 + oz);
                            if (f >= 0) {
                                sum += wxy * kWeights[oz] * fineR[f];
                            }
                        }
                    }
                }
                coarseB[self] = sum * (1.f / 512.f);
            }
        }
    }
}

void
pyroMultigridProlongTile(const PyroMultigridLevel& fine,
                         const PyroMultigridLevel& coarse,
                         std::int32_t slot,
                         const float* coarseX,
                         float* fineX)
{
    const std::size_t s = static_cast<std::size_t>(slot);
    if (!fine.tileHasFluid[s]) {
        return;
    }
    const std::int32_t parent = fine.parentSlots[s];
    if (parent < 0) {
        return;
    }
    const std::int32_t* nb = neighbourRow(coarse.topology, static_cast<std::size_t>(parent));
    const SparseTileCoord t = fine.topology.coordOf(slot);
    // Fine tile t covers the half of coarse tile t >> 1 starting at 4 * (t & 1).
    const int ox = 4 * (t.x & 1);
    const int oy = 4 * (t.y & 1);
    const int oz = 4 * (t.z & 1);
    const std::size_t base = s * kVoxels;
    for (int ix = 0; ix < kDim; ++ix) {
        const int cx = ox + (ix >> 1);
        const int sx = (ix & 1) ? 1 : -1;
        for (int iy = 0; iy < kDim; ++iy) {
            const int cy = oy + (iy >> 1);
            const int sy = (iy & 1) ? 1 : -1;
            for (int iz = 0; iz < kDim; ++iz) {
                const std::size_t self = base + static_cast<std::size_t>(sparseTileVoxelOffset(ix, iy, iz));
                if (fine.cellTypes[self] != kFluid) {
                    continue;
                }
                const int cz = oz + (iz >> 1);
                const int sz = (iz & 1) ? 1 : -1;
                float sum = 0.f;
                for (int corner = 0; corner < 8; ++corner) {
                    const int bx = (corner >> 2) & 1;
                    const int by = (corner >> 1) & 1;
                    const int bz = corner & 1;
                    const std::int64_t c = cellAt(nb, cx + bx * sx, cy + by * sy, cz + bz * sz);
                    if (c < 0 || coarse.cellTypes[c] != kFluid) {
                        continue;
                    }
                    const float w = (bx ? 0.25f : 0.75f) * (by ? 0.25f : 0.75f) * (bz ? 0.25f : 0.75f);
                    sum += w * coarseX[c];
                }
                fineX[self] += sum;
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------
// PyroMultigrid

void
PyroMultigrid::build(const SparseTileTopology& topology,
                     std::vector<std::uint8_t> cellTypes,
                     std::array<std::vector<float>, 3> faceWeights,
                     const PyroMultigridSettings& settings)
{
    const std::size_t cells = topology.tileCount() * kVoxels;
    if (cellTypes.size() != cells || faceWeights[0].size() != cells || faceWeights[1].size() != cells || faceWeights[2].size() != cells) {
        throw std::invalid_argument("PyroMultigrid: cell tables must hold 512 entries per tile");
    }
    if (!(settings.diagonalShift >= 0.) || !(settings.coupling > 0.) || !std::isfinite(settings.diagonalShift) || !std::isfinite(settings.coupling)) {
        throw std::invalid_argument("PyroMultigrid: the diagonal shift must be non-negative and the coupling positive");
    }
    if (sameHierarchy(topology, cellTypes, faceWeights, settings)) {
        _settings.smoothingSweeps = settings.smoothingSweeps;
        _settings.coarsestSweeps = settings.coarsestSweeps;

        return;
    }
    _complete = false;
    _settings = settings;
    _levels.clear();
    _x.clear();
    _b.clear();
    _scratch.clear();
    _floating.clear();
    _floatingCount = 0;
    _tileRegionOffsets.clear();
    _tileRegions.clear();

    PyroMultigridLevel level0;
    level0.topology = topology;
    level0.cellTypes = std::move(cellTypes);
    level0.faceWeights = std::move(faceWeights);
    level0.diagonalShift = static_cast<float>(settings.diagonalShift);
    level0.coupling = static_cast<float>(settings.coupling);
    finishLevel(level0);
    _levels.push_back(std::move(level0));

    const int maxLevels = std::max(1, settings.maxLevels);
    while (static_cast<int>(_levels.size()) < maxLevels && _levels.back().fluidCells > settings.coarsestFluidCells) {
        buildCoarser(_levels.back(), static_cast<int>(_levels.size()) - 1);
        if (_levels.back().fluidCells == 0) {
            _levels.pop_back();
            break;
        }
    }

    for (std::size_t l = 0; l < _levels.size(); ++l) {
        PyroMultigridLevel& fine = _levels[l];
        fine.parentSlots.assign(fine.topology.tileCount(), -1);
        if (l + 1 < _levels.size()) {
            const SparseTileTopology& coarse = _levels[l + 1].topology;
            for (std::size_t slot = 0; slot < fine.topology.tileCount(); ++slot) {
                const SparseTileCoord c = fine.topology.coordOf(static_cast<std::int32_t>(slot));
                fine.parentSlots[slot] = coarse.slotOf({ c.x >> 1, c.y >> 1, c.z >> 1 });
            }
        }
    }

    _x.resize(_levels.size());
    _b.resize(_levels.size());
    _scratch.resize(_levels.size());
    for (std::size_t l = 0; l < _levels.size(); ++l) {
        const std::size_t n = _levels[l].cellCount();
        if (l > 0) {
            _x[l].assign(n, 0.f);
            _b[l].assign(n, 0.f);
        }
        if (l + 1 < _levels.size()) {
            _scratch[l].assign(n, 0.f);
        }
    }

    if (settings.diagonalShift == 0.) {
        findFloatingRegions();
    }
    static std::atomic<std::uint64_t> builds { 0 };
    _revision = ++builds;
    _complete = true;
}

bool
PyroMultigrid::sameHierarchy(const SparseTileTopology& topology,
                             const std::vector<std::uint8_t>& cellTypes,
                             const std::array<std::vector<float>, 3>& faceWeights,
                             const PyroMultigridSettings& settings) const
{
    if (!_complete || _levels.empty()) {
        return false;
    }
    const PyroMultigridWalls& a = _settings.walls;
    const PyroMultigridWalls& b = settings.walls;
    if (_settings.diagonalShift != settings.diagonalShift || _settings.coupling != settings.coupling || a.enabled != b.enabled
        || (a.enabled && (a.min != b.min || a.max != b.max || a.closed != b.closed)) || _settings.maxLevels != settings.maxLevels
        || _settings.coarsestFluidCells != settings.coarsestFluidCells) {
        return false;
    }
    const PyroMultigridLevel& level = _levels.front();
    if (level.topology.identity() != topology.identity() && level.topology.coords() != topology.coords()) {
        return false;
    }
    const std::size_t tiles = topology.tileCount();
    std::vector<std::uint8_t> differs(tiles, 0);
    forEachSlot(tiles, [&](std::size_t slot) {
        const std::size_t first = slot * kVoxels;
        bool d = std::memcmp(level.cellTypes.data() + first, cellTypes.data() + first, kVoxels) != 0;
        for (std::size_t axis = 0; axis < 3 && !d; ++axis) {
            d = std::memcmp(level.faceWeights[axis].data() + first, faceWeights[axis].data() + first, kVoxels * sizeof(float)) != 0;
        }
        differs[slot] = d ? 1 : 0;
    });

    return std::find(differs.begin(), differs.end(), std::uint8_t(1)) == differs.end();
}

void
PyroMultigrid::buildCoarser(const PyroMultigridLevel& fine,
                            int fineIndex)
{
    const std::size_t fineTiles = fine.topology.tileCount();
    std::vector<std::uint8_t> hasDomain(fineTiles, 0);
    forEachSlot(fineTiles, [&](std::size_t slot) {
        const std::uint8_t* types = fine.cellTypes.data() + slot * kVoxels;
        hasDomain[slot] = std::any_of(types, types + kVoxels, [](std::uint8_t t) { return t != kVacuum; }) ? 1 : 0;
    });
    std::vector<SparseTileCoord> parents;
    for (std::size_t slot = 0; slot < fineTiles; ++slot) {
        if (hasDomain[slot]) {
            const SparseTileCoord c = fine.topology.coordOf(static_cast<std::int32_t>(slot));
            parents.push_back({ c.x >> 1, c.y >> 1, c.z >> 1 });
        }
    }
    std::sort(parents.begin(), parents.end());
    parents.erase(std::unique(parents.begin(), parents.end()), parents.end());

    // Per coarse cell of a tile: bit 0 when a child is fluid, bit 1 when a child is not vacuum.
    const auto childMask = [&fine](const SparseTileCoord& tile, std::uint8_t* out) {
        std::int32_t children[8];
        for (int d = 0; d < 8; ++d) {
            children[d] = fine.topology.slotOf({ 2 * tile.x + ((d >> 2) & 1), 2 * tile.y + ((d >> 1) & 1), 2 * tile.z + (d & 1) });
        }
        for (int cx = 0; cx < kDim; ++cx) {
            for (int cy = 0; cy < kDim; ++cy) {
                for (int cz = 0; cz < kDim; ++cz) {
                    const std::int32_t fs = children[((cx >> 2) << 2) | ((cy >> 2) << 1) | (cz >> 2)];
                    std::uint8_t m = 0;
                    if (fs >= 0) {
                        const std::uint8_t* types = fine.cellTypes.data() + static_cast<std::size_t>(fs) * kVoxels;
                        for (int c = 0; c < 8; ++c) {
                            const std::uint8_t t = types[sparseTileVoxelOffset(((2 * cx) & kMask) + ((c >> 2) & 1), ((2 * cy) & kMask) + ((c >> 1) & 1),
                                                                               ((2 * cz) & kMask) + (c & 1))];
                            if (t == kFluid) {
                                m |= 1;
                            }
                            if (t != kVacuum) {
                                m |= 2;
                            }
                        }
                    }
                    out[sparseTileVoxelOffset(cx, cy, cz)] = m;
                }
            }
        }
    };

    std::vector<std::uint8_t> parentMasks(parents.size() * kVoxels);
    forEachSlot(parents.size(), [&](std::size_t p) { childMask(parents[p], parentMasks.data() + p * kVoxels); });

    // A coarse cell outside the vacuum on a tile's upper border needs the next tile for its upper face.
    std::vector<SparseTileCoord> coords = parents;
    for (std::size_t p = 0; p < parents.size(); ++p) {
        const std::uint8_t* m = parentMasks.data() + p * kVoxels;
        bool border[3] = { false, false, false };
        for (int u = 0; u < kDim; ++u) {
            for (int v = 0; v < kDim; ++v) {
                border[0] = border[0] || (m[sparseTileVoxelOffset(kMask, u, v)] & 2);
                border[1] = border[1] || (m[sparseTileVoxelOffset(u, kMask, v)] & 2);
                border[2] = border[2] || (m[sparseTileVoxelOffset(u, v, kMask)] & 2);
            }
        }
        const SparseTileCoord c = parents[p];
        if (border[0]) {
            coords.push_back({ c.x + 1, c.y, c.z });
        }
        if (border[1]) {
            coords.push_back({ c.x, c.y + 1, c.z });
        }
        if (border[2]) {
            coords.push_back({ c.x, c.y, c.z + 1 });
        }
    }

    PyroMultigridLevel coarse;
    coarse.topology.assign(std::move(coords));
    const std::size_t tiles = coarse.topology.tileCount();
    coarse.diagonalShift = fine.diagonalShift;
    coarse.coupling = fine.coupling * 0.25f;
    coarse.childSlots.assign(tiles * 8, -1);
    coarse.cellTypes.assign(tiles * kVoxels, kVacuum);
    for (int a = 0; a < 3; ++a) {
        coarse.faceWeights[static_cast<std::size_t>(a)].assign(tiles * kVoxels, 1.f);
    }
    std::vector<std::uint8_t> masks(tiles * kVoxels, 0);
    const PyroMultigridWalls& walls = _settings.walls;

    forEachSlot(tiles, [&](std::size_t slot) {
        const SparseTileCoord tile = coarse.topology.coordOf(static_cast<std::int32_t>(slot));
        std::int32_t* children = coarse.childSlots.data() + slot * 8;
        for (int d = 0; d < 8; ++d) {
            children[d] = fine.topology.slotOf({ 2 * tile.x + ((d >> 2) & 1), 2 * tile.y + ((d >> 1) & 1), 2 * tile.z + (d & 1) });
        }
        const auto parent = std::lower_bound(parents.begin(), parents.end(), tile);
        if (parent != parents.end() && *parent == tile) {
            const std::size_t p = static_cast<std::size_t>(parent - parents.begin());
            std::copy(parentMasks.begin() + static_cast<std::ptrdiff_t>(p * kVoxels), parentMasks.begin() + static_cast<std::ptrdiff_t>((p + 1) * kVoxels),
                      masks.begin() + static_cast<std::ptrdiff_t>(slot * kVoxels));
        }

        // A coarse face's weight is the mean of the four fine faces it covers. A fine cell in an
        // inactive tile is vacuum on both sides of its lower face, which is open unless it lies
        // past a closed wall.
        for (int cx = 0; cx < kDim; ++cx) {
            for (int cy = 0; cy < kDim; ++cy) {
                for (int cz = 0; cz < kDim; ++cz) {
                    const std::size_t self = slot * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(cx, cy, cz));
                    const std::int32_t fs = children[((cx >> 2) << 2) | ((cy >> 2) << 1) | (cz >> 2)];
                    const std::int64_t g[3] = { 2 * (std::int64_t(tile.x) * kDim + cx), 2 * (std::int64_t(tile.y) * kDim + cy),
                                                2 * (std::int64_t(tile.z) * kDim + cz) };
                    for (int a = 0; a < 3; ++a) {
                        float sum = 0.f;
                        for (int c = 0; c < 4; ++c) {
                            int d[3] = { 0, 0, 0 };
                            d[(a + 1) % 3] = c & 1;
                            d[(a + 2) % 3] = (c >> 1) & 1;
                            if (fs >= 0) {
                                const int off = sparseTileVoxelOffset(((2 * cx) & kMask) + d[0], ((2 * cy) & kMask) + d[1], ((2 * cz) & kMask) + d[2]);
                                sum += fine.faceWeights[static_cast<std::size_t>(a)][static_cast<std::size_t>(fs) * kVoxels + static_cast<std::size_t>(off)];
                            } else {
                                std::int64_t f[3] = { g[0] + d[0], g[1] + d[1], g[2] + d[2] };
                                const bool closedHere = walls.pastClosedSide(fineIndex, f[0], f[1], f[2]);
                                --f[a];
                                const bool closedBelow = walls.pastClosedSide(fineIndex, f[0], f[1], f[2]);
                                sum += (closedHere || closedBelow) ? 0.f : 1.f;
                            }
                        }
                        coarse.faceWeights[static_cast<std::size_t>(a)][self] = 0.25f * sum;
                    }
                }
            }
        }
    });

    const bool shifted = coarse.diagonalShift > 0.f;
    forEachSlot(tiles, [&](std::size_t slot) {
        const std::int32_t* nb = neighbourRow(coarse.topology, slot);
        for (int cx = 0; cx < kDim; ++cx) {
            for (int cy = 0; cy < kDim; ++cy) {
                for (int cz = 0; cz < kDim; ++cz) {
                    const std::size_t self = slot * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(cx, cy, cz));
                    const std::uint8_t m = masks[self];
                    if ((m & 1) && (shifted || sumWeightsAround(coarse, nb, self, cx, cy, cz) > 0.)) {
                        coarse.cellTypes[self] = kFluid;
                    } else if (m & 2) {
                        coarse.cellTypes[self] = kSolid;
                    }
                }
            }
        }
    });

    finishLevel(coarse);
    _levels.push_back(std::move(coarse));
}

void
PyroMultigrid::findFloatingRegions()
{
    const PyroMultigridLevel& level = _levels.front();
    const std::size_t tiles = level.topology.tileCount();
    const std::uint8_t* types = level.cellTypes.data();
    const std::array<const float*, 3> weights = { level.faceWeights[0].data(), level.faceWeights[1].data(), level.faceWeights[2].data() };

    // Numbered after the components of the earlier slots, the components of a tile sort by the
    // index of their first cell, the order the regions are numbered in.
    std::vector<std::uint16_t> local(level.cellCount(), kNoComponent);
    std::vector<TileComponents> parts(tiles);
    forEachSlot(tiles, [&](std::size_t slot) {
        if (level.tileHasFluid[slot]) {
            parts[slot] = tileComponents(types, weights, neighbourRow(level.topology, slot), slot, local.data());
        }
    });
    std::vector<std::uint64_t> base(tiles + 1, 0);
    for (std::size_t slot = 0; slot < tiles; ++slot) {
        base[slot + 1] = base[slot] + parts[slot].count;
    }
    const std::uint64_t components = base[tiles];

    std::vector<std::int32_t> regionOf;
    if (components <= std::numeric_limits<std::uint32_t>::max()) {
        regionOf = floatingComponentRegions<std::uint32_t>(parts, base, local.data());
    } else {
        regionOf = floatingComponentRegions<std::uint64_t>(parts, base, local.data());
    }
    _floatingCount = 0;
    for (std::int32_t r : regionOf) {
        _floatingCount = std::max(_floatingCount, static_cast<std::size_t>(r + 1));
    }

    _tileRegionOffsets.assign(tiles + 1, 0);
    _tileRegions.clear();
    if (_floatingCount == 0) {
        _floating.clear();

        return;
    }
    _floating.assign(level.cellCount(), -1);
    forEachSlot(tiles, [&](std::size_t slot) {
        for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
            if (local[i] != kNoComponent) {
                _floating[i] = regionOf[base[slot] + local[i]];
            }
        }
    });
    // Every component of a tile has a cell in it, so its regions are those of its components.
    for (std::size_t slot = 0; slot < tiles; ++slot) {
        _tileRegionOffsets[slot] = static_cast<std::uint32_t>(_tileRegions.size());
        const std::size_t first = _tileRegions.size();
        for (std::uint64_t c = base[slot]; c < base[slot + 1]; ++c) {
            if (regionOf[c] >= 0) {
                _tileRegions.push_back(regionOf[c]);
            }
        }
        std::sort(_tileRegions.begin() + static_cast<std::ptrdiff_t>(first), _tileRegions.end());
        _tileRegions.erase(std::unique(_tileRegions.begin() + static_cast<std::ptrdiff_t>(first), _tileRegions.end()), _tileRegions.end());
    }
    _tileRegionOffsets[tiles] = static_cast<std::uint32_t>(_tileRegions.size());
}

void
PyroMultigrid::removeFloatingMeans(float* v,
                                   bool* removed) const
{
    if (_floatingCount == 0) {
        return;
    }
    const std::size_t tiles = _levels.front().topology.tileCount();
    std::vector<double> sums(_tileRegions.size(), 0.);
    std::vector<double> magnitudes(_tileRegions.size(), 0.);
    std::vector<double> counts(_tileRegions.size(), 0.);
    forEachSlot(tiles, [&](std::size_t slot) {
        const std::uint32_t begin = _tileRegionOffsets[slot];
        const std::uint32_t end = _tileRegionOffsets[slot + 1];
        for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
            const std::int32_t r = _floating[i];
            if (r < 0) {
                continue;
            }
            const auto at = std::lower_bound(_tileRegions.begin() + begin, _tileRegions.begin() + end, r);
            const std::size_t k = static_cast<std::size_t>(at - _tileRegions.begin());
            sums[k] += v[i];
            magnitudes[k] += std::fabs(v[i]);
            counts[k] += 1.;
        }
    });
    std::vector<double> regionSum(_floatingCount, 0.);
    std::vector<double> regionMagnitude(_floatingCount, 0.);
    std::vector<double> regionCount(_floatingCount, 0.);
    for (std::size_t k = 0; k < _tileRegions.size(); ++k) {
        const std::size_t r = static_cast<std::size_t>(_tileRegions[k]);
        regionSum[r] += sums[k];
        regionMagnitude[r] += magnitudes[k];
        regionCount[r] += counts[k];
    }
    std::vector<float> mean(_floatingCount, 0.f);
    for (std::size_t r = 0; r < _floatingCount; ++r) {
        mean[r] = static_cast<float>(regionSum[r] / regionCount[r]);
        // Rounding alone leaves a sum of about 1e-7 of the magnitudes; anything well above that
        // is a real net source.
        if (removed && std::fabs(regionSum[r]) > 1e-5 * regionMagnitude[r]) {
            *removed = true;
        }
    }
    forEachSlot(tiles, [&](std::size_t slot) {
        if (_tileRegionOffsets[slot] == _tileRegionOffsets[slot + 1]) {
            return;
        }
        for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
            if (_floating[i] >= 0) {
                v[i] -= mean[static_cast<std::size_t>(_floating[i])];
            }
        }
    });
}

void
PyroMultigrid::applyOperator(int level,
                             const float* x,
                             float* out) const
{
    const PyroMultigridLevel& l = _levels[static_cast<std::size_t>(level)];
    forEachSlot(l.topology.tileCount(), [&](std::size_t slot) {
        const std::size_t base = slot * kVoxels;
        std::fill(out + base, out + base + kVoxels, 0.f);
        if (!l.tileHasFluid[slot]) {
            return;
        }
        const std::int32_t* nb = neighbourRow(l.topology, slot);
        for (int ix = 0; ix < kDim; ++ix) {
            for (int iy = 0; iy < kDim; ++iy) {
                for (int iz = 0; iz < kDim; ++iz) {
                    const std::size_t self = base + static_cast<std::size_t>(sparseTileVoxelOffset(ix, iy, iz));
                    if (l.cellTypes[self] != kFluid) {
                        continue;
                    }
                    float diag, off;
                    operatorRow(l, nb, self, ix, iy, iz, x, diag, off);
                    out[self] = diag * x[self] - off;
                }
            }
        }
    });
}

void
PyroMultigrid::vCycle(const float* r,
                      float* z)
{
    const std::size_t levels = _levels.size();
    std::fill(z, z + _levels.front().cellCount(), 0.f);
    const auto bOf = [&](std::size_t l) -> const float* { return l == 0 ? r : _b[l].data(); };
    const auto xOf = [&](std::size_t l) -> float* { return l == 0 ? z : _x[l].data(); };
    const auto sweep = [&](std::size_t l, int colour) {
        const PyroMultigridLevel& level = _levels[l];
        const float* b = bOf(l);
        float* x = xOf(l);
        forEachSlot(level.topology.tileCount(), [&](std::size_t slot) { pyroMultigridSmoothTile(level, static_cast<std::int32_t>(slot), colour, b, x); });
    };
    const int nu = std::max(1, _settings.smoothingSweeps);

    for (std::size_t l = 0; l + 1 < levels; ++l) {
        if (l > 0) {
            std::fill(_x[l].begin(), _x[l].end(), 0.f);
        }
        for (int i = 0; i < nu; ++i) {
            sweep(l, 0);
            sweep(l, 1);
        }
        const PyroMultigridLevel& fine = _levels[l];
        const PyroMultigridLevel& coarse = _levels[l + 1];
        const float* b = bOf(l);
        const float* x = xOf(l);
        float* res = _scratch[l].data();
        forEachSlot(fine.topology.tileCount(), [&](std::size_t slot) { pyroMultigridResidualTile(fine, static_cast<std::int32_t>(slot), b, x, res); });
        float* coarseB = _b[l + 1].data();
        forEachSlot(coarse.topology.tileCount(), [&](std::size_t slot) { pyroMultigridRestrictTile(coarse, fine, static_cast<std::int32_t>(slot), res, coarseB); });
    }

    const std::size_t last = levels - 1;
    if (last > 0) {
        std::fill(_x[last].begin(), _x[last].end(), 0.f);
    }
    const int coarsest = std::max(1, _settings.coarsestSweeps);
    for (int i = 0; i < coarsest; ++i) {
        sweep(last, 0);
        sweep(last, 1);
    }
    for (int i = 0; i < coarsest; ++i) {
        sweep(last, 1);
        sweep(last, 0);
    }

    for (std::size_t l = last; l-- > 0;) {
        const PyroMultigridLevel& fine = _levels[l];
        const PyroMultigridLevel& coarse = _levels[l + 1];
        const float* coarseX = _x[l + 1].data();
        float* x = xOf(l);
        forEachSlot(fine.topology.tileCount(), [&](std::size_t slot) { pyroMultigridProlongTile(fine, coarse, static_cast<std::int32_t>(slot), coarseX, x); });
        for (int i = 0; i < nu; ++i) {
            sweep(l, 1);
            sweep(l, 0);
        }
    }
}

PyroSolveStats
PyroMultigrid::solve(std::vector<float>& b,
                     std::vector<float>& x,
                     const PyroSolveSettings& settings)
{
    PyroSolveStats stats;
    if (_levels.empty()) {
        x.clear();
        stats.converged = true;

        return stats;
    }
    const PyroMultigridLevel& level = _levels.front();
    const std::size_t n = level.cellCount();
    if (b.size() != n) {
        throw std::invalid_argument("PyroMultigrid: the right-hand side must hold 512 entries per level-0 tile");
    }
    x.assign(n, 0.f);
    const std::size_t tiles = level.topology.tileCount();
    forEachSlot(tiles, [&](std::size_t slot) {
        for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
            if (level.cellTypes[i] != kFluid) {
                b[i] = 0.f;
            }
        }
    });
    removeFloatingMeans(b.data(), &stats.removedNetSource);

    const double tolerance = std::max(0., settings.tolerance);
    const int maxIterations = std::max(1, settings.maxIterations);
    std::vector<float> r(n), z(n), p(n), ap(n);
    const auto trueResidual = [&]() {
        applyOperator(0, x.data(), ap.data());
        forEachSlot(tiles, [&](std::size_t slot) {
            for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
                r[i] = level.cellTypes[i] == kFluid ? b[i] - ap[i] : 0.f;
            }
        });

        return maxAbs(level, r.data());
    };
    const auto precondition = [&]() {
        vCycle(r.data(), z.data());
        removeFloatingMeans(z.data(), nullptr);
    };

    const auto stopped = [&settings]() {
        return settings.aborted && settings.aborted();
    };
    // Each pass restarts CG from the true residual, so float drift in the recurrence cannot report
    // convergence the returned x does not have.
    while (true) {
        if (stopped()) {
            break;
        }
        stats.residual = trueResidual();
        if (stats.residual <= tolerance) {
            stats.converged = true;
            break;
        }
        if (stats.iterations >= maxIterations) {
            break;
        }
        if (settings.method == PyroSolveMethod::eSingleVCycle) {
            if (stats.iterations >= 1) {
                break;
            }
            precondition();
            forEachSlot(tiles, [&](std::size_t slot) {
                for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
                    x[i] += z[i];
                }
            });
            stats.iterations = 1;
            continue;
        }

        precondition();
        p = z;
        double rz = dot(level, r.data(), z.data());
        const int before = stats.iterations;
        while (stats.iterations < maxIterations) {
            if (stopped()) {
                break;
            }
            applyOperator(0, p.data(), ap.data());
            const double pap = dot(level, p.data(), ap.data());
            if (!(pap > 0.) || !(rz > 0.)) {
                break;
            }
            const float alpha = static_cast<float>(rz / pap);
            forEachSlot(tiles, [&](std::size_t slot) {
                for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
                    x[i] += alpha * p[i];
                    r[i] -= alpha * ap[i];
                }
            });
            ++stats.iterations;
            if (maxAbs(level, r.data()) <= tolerance) {
                break;
            }
            precondition();
            const double rzNext = dot(level, r.data(), z.data());
            const float beta = static_cast<float>(rzNext / rz);
            rz = rzNext;
            forEachSlot(tiles, [&](std::size_t slot) {
                for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
                    p[i] = z[i] + beta * p[i];
                }
            });
        }
        if (stats.iterations == before) {
            break;
        }
    }

    removeFloatingMeans(x.data(), nullptr);
    if (_floatingCount > 0) {
        stats.residual = trueResidual();
        stats.converged = stats.residual <= tolerance;
    }

    return stats;
}

// ---------------------------------------------------------------------------------------------
// Pressure projection

namespace {

void
checkField(int index,
           int count,
           const char* what)
{
    if (index >= count) {
        throw std::invalid_argument(std::string("PyroPressureSolver: no such ") + what + " field");
    }
}

// Marks the velocity voxels of tile t whose box overlaps an active scalar tile. The tolerance only
// absorbs rounding of the scale ratio and stays below a voxel at 2^31 voxels.
void
overlapOfTile(const SparseTileField& field,
              const SparseTileCoord& t,
              std::uint8_t* out)
{
    const double s = field.velocityVoxelScale();
    const std::int32_t tc[3] = { t.x, t.y, t.z };
    std::int64_t lo[3][kDim], hi[3][kDim];
    for (int a = 0; a < 3; ++a) {
        for (int v = 0; v < kDim; ++v) {
            const double g = static_cast<double>(std::int64_t(tc[a]) * kDim + v);
            const double from = g * s;
            const double to = (g + 1.) * s;
            const double tol = 1e-12 * std::max(1., std::max(std::fabs(from), std::fabs(to)));
            const double first = std::floor(from + tol);
            const double last = std::max(first, std::ceil(to - tol) - 1.);
            lo[a][v] = floorDiv(static_cast<std::int64_t>(first), kDim);
            hi[a][v] = floorDiv(static_cast<std::int64_t>(last), kDim);
        }
    }
    const std::int64_t base[3] = { lo[0][0], lo[1][0], lo[2][0] };
    const std::int64_t extent[3] = { hi[0][kDim - 1] - base[0] + 1, hi[1][kDim - 1] - base[1] + 1, hi[2][kDim - 1] - base[2] + 1 };
    std::vector<std::uint8_t> active(static_cast<std::size_t>(extent[0] * extent[1] * extent[2]), 0);
    for (std::int64_t x = 0; x < extent[0]; ++x) {
        for (std::int64_t y = 0; y < extent[1]; ++y) {
            for (std::int64_t z = 0; z < extent[2]; ++z) {
                const std::int64_t c[3] = { base[0] + x, base[1] + y, base[2] + z };
                if (!sparseTileCoordRepresentable(c[0]) || !sparseTileCoordRepresentable(c[1]) || !sparseTileCoordRepresentable(c[2])) {
                    continue;
                }
                active[static_cast<std::size_t>((x * extent[1] + y) * extent[2] + z)]
                    = field.isTileActive({ static_cast<std::int32_t>(c[0]), static_cast<std::int32_t>(c[1]), static_cast<std::int32_t>(c[2]) }) ? 1 : 0;
            }
        }
    }
    for (int x = 0; x < kDim; ++x) {
        for (int y = 0; y < kDim; ++y) {
            for (int z = 0; z < kDim; ++z) {
                bool any = false;
                for (std::int64_t i = lo[0][x]; i <= hi[0][x] && !any; ++i) {
                    for (std::int64_t j = lo[1][y]; j <= hi[1][y] && !any; ++j) {
                        for (std::int64_t k = lo[2][z]; k <= hi[2][z] && !any; ++k) {
                            any = active[static_cast<std::size_t>(((i - base[0]) * extent[1] + (j - base[1])) * extent[2] + (k - base[2]))] != 0;
                        }
                    }
                }
                out[sparseTileVoxelOffset(x, y, z)] = any ? 1 : 0;
            }
        }
    }
}

// Samples a scalar field at velocity cell centres. On a shared lattice the centres are the scalar
// voxels, read directly; otherwise they are interpolated.
class CellSampler {
public:
    CellSampler(const SparseTileField& field,
                int scalar)
        : _field(field)
        , _scalar(scalar)
        , _direct(field.velocityVoxelScale() == 1.)
    {
    }

    bool enabled() const { return _scalar >= 0; }

    void tile(const SparseTileCoord& t,
              float* out) const
    {
        if (_direct) {
            const std::int32_t slot = _field.topology().slotOf(t);
            if (slot < 0) {
                std::fill(out, out + kVoxels, _field.scalarBackground(_scalar));
            } else {
                const float* data = _field.scalarData(_scalar) + static_cast<std::size_t>(slot) * kVoxels;
                std::copy(data, data + kVoxels, out);
            }

            return;
        }
        for (int x = 0; x < kDim; ++x) {
            for (int y = 0; y < kDim; ++y) {
                for (int z = 0; z < kDim; ++z) {
                    out[sparseTileVoxelOffset(x, y, z)] = at(std::int64_t(t.x) * kDim + x, std::int64_t(t.y) * kDim + y, std::int64_t(t.z) * kDim + z);
                }
            }
        }
    }

    float at(std::int64_t i,
             std::int64_t j,
             std::int64_t k) const
    {
        const SparseTileVec3d world = _field.velocityIndexToWorld({ double(i), double(j), double(k) });

        return _field.sampleScalar(_scalar, world);
    }

private:
    const SparseTileField& _field;
    int _scalar;
    bool _direct;
};

float
clamp01(float v)
{
    return std::isfinite(v) ? std::min(1.f, std::max(0.f, v)) : 0.f;
}

// Whether the lower a-face of cell index g along a joins the domain to a vacuum cell in a layer a
// plane cuts; dc and dm say whether the cells above and below that face are in the domain.
bool
closesCutLayer(const PyroMultigridWalls& walls,
               int a,
               std::int64_t g,
               bool dc,
               bool dm)
{
    const std::size_t lo = static_cast<std::size_t>(2 * a);
    const std::size_t hi = lo + 1;

    return walls.enabled
        && ((walls.closed[lo] && walls.cut[lo] && g == std::int64_t(walls.min[static_cast<std::size_t>(a)]) + 1 && dc && !dm)
            || (walls.closed[hi] && walls.cut[hi] && g == std::int64_t(walls.max[static_cast<std::size_t>(a)]) - 1 && !dc && dm));
}

} // namespace

PyroPressureSystem
pyroPressureSystem(const SparseTileField& field,
                   const PyroPressureSettings& settings)
{
    checkField(settings.solidFractionField, field.scalarFieldCount(), "solid fraction");
    checkField(settings.solidDistanceField, field.scalarFieldCount(), "solid distance");
    checkField(settings.goalDivergenceField, field.scalarFieldCount(), "goal divergence");
    checkField(settings.solidVelocityField, field.vectorFieldCount(), "solid velocity");

    const SparseTileTopology& topology = field.velocityTopology();
    const std::size_t tiles = topology.tileCount();
    const std::size_t cells = tiles * kVoxels;
    const PyroMultigridWalls& walls = settings.walls;
    const CellSampler fraction(field, settings.solidFractionField);
    const CellSampler distance(field, settings.solidDistanceField);
    const CellSampler goal(field, settings.goalDivergenceField);
    const float hv = static_cast<float>(field.velocityVoxelSize());
    const auto distanceFraction = [hv](float d) { return clamp01(0.5f - d / hv); };

    std::vector<std::uint8_t> domain(cells, 0);
    std::vector<float> solid(cells, 0.f);
    std::vector<float> goals(cells, 0.f);
    forEachSlot(tiles, [&](std::size_t slot) {
        const SparseTileCoord t = topology.coordOf(static_cast<std::int32_t>(slot));
        std::uint8_t* d = domain.data() + slot * kVoxels;
        overlapOfTile(field, t, d);
        if (walls.enabled) {
            for (int x = 0; x < kDim; ++x) {
                for (int y = 0; y < kDim; ++y) {
                    for (int z = 0; z < kDim; ++z) {
                        const std::int64_t i = std::int64_t(t.x) * kDim + x;
                        const std::int64_t j = std::int64_t(t.y) * kDim + y;
                        const std::int64_t k = std::int64_t(t.z) * kDim + z;
                        if (!walls.inside(i, j, k) && !walls.pastClosedSide(0, i, j, k)) {
                            d[sparseTileVoxelOffset(x, y, z)] = 0;
                        }
                    }
                }
            }
        }
        if (fraction.enabled()) {
            fraction.tile(t, solid.data() + slot * kVoxels);
            for (std::size_t i = slot * kVoxels; i < (slot + 1) * kVoxels; ++i) {
                solid[i] = clamp01(solid[i]);
            }
        }
        if (distance.enabled()) {
            std::array<float, kVoxels> d;
            distance.tile(t, d.data());
            float* s = solid.data() + slot * kVoxels;
            for (std::size_t i = 0; i < kVoxels; ++i) {
                s[i] = std::max(s[i], distanceFraction(d[i]));
            }
        }
        if (goal.enabled()) {
            goal.tile(t, goals.data() + slot * kVoxels);
        }
    });

    // The velocity tiles cover every upper face of the overlapping voxels; a voxel that only
    // overlaps by the rounding margin may miss it, and is left out rather than lose a face.
    forEachSlot(tiles, [&](std::size_t slot) {
        const std::int32_t* nb = neighbourRow(topology, slot);
        for (int x = 0; x < kDim; ++x) {
            for (int y = 0; y < kDim; ++y) {
                for (int z = 0; z < kDim; ++z) {
                    std::uint8_t& d = domain[slot * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z))];
                    if (d && (cellAt(nb, x + 1, y, z) < 0 || cellAt(nb, x, y + 1, z) < 0 || cellAt(nb, x, y, z + 1) < 0)) {
                        d = 0;
                    }
                }
            }
        }
    });

    std::array<std::vector<float>, 3> weights;
    std::array<std::vector<float>, 3> fixedFlux;
    for (int a = 0; a < 3; ++a) {
        weights[static_cast<std::size_t>(a)].assign(cells, 1.f);
        fixedFlux[static_cast<std::size_t>(a)].assign(cells, 0.f);
    }
    forEachSlot(tiles, [&](std::size_t slot) {
        const SparseTileCoord t = topology.coordOf(static_cast<std::int32_t>(slot));
        const std::int32_t* nb = neighbourRow(topology, slot);
        for (int x = 0; x < kDim; ++x) {
            for (int y = 0; y < kDim; ++y) {
                for (int z = 0; z < kDim; ++z) {
                    const std::size_t self = slot * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                    const std::int64_t g[3] = { std::int64_t(t.x) * kDim + x, std::int64_t(t.y) * kDim + y, std::int64_t(t.z) * kDim + z };
                    const bool dc = domain[self] != 0;
                    for (int a = 0; a < 3; ++a) {
                        int q[3] = { x, y, z };
                        --q[a];
                        const std::int64_t below = cellAt(nb, q[0], q[1], q[2]);
                        std::int64_t m[3] = { g[0], g[1], g[2] };
                        --m[a];
                        const bool dm = below >= 0 && domain[static_cast<std::size_t>(below)] != 0;
                        float w;
                        float fixed = 0.f;
                        if (walls.pastClosedSide(0, g[0], g[1], g[2]) || walls.pastClosedSide(0, m[0], m[1], m[2])
                            || closesCutLayer(walls, a, g[a], dc, dm)) {
                            w = 0.f;
                        } else if (!dc && !dm) {
                            w = 1.f;
                        } else {
                            float fm = 0.f;
                            if (below >= 0) {
                                fm = solid[static_cast<std::size_t>(below)];
                            } else {
                                if (fraction.enabled()) {
                                    fm = clamp01(fraction.at(m[0], m[1], m[2]));
                                }
                                if (distance.enabled()) {
                                    fm = std::max(fm, distanceFraction(distance.at(m[0], m[1], m[2])));
                                }
                            }
                            w = 1.f - std::max(solid[self], fm);
                            if (w < 1.f && settings.solidVelocityField >= 0) {
                                const SparseTileVec3d p = field.velocityFaceToWorld(a, static_cast<int>(g[0]), static_cast<int>(g[1]), static_cast<int>(g[2]));
                                fixed = (1.f - w) * field.sampleVector(settings.solidVelocityField, p)[static_cast<std::size_t>(a)];
                            }
                        }
                        weights[static_cast<std::size_t>(a)][self] = w;
                        fixedFlux[static_cast<std::size_t>(a)][self] = fixed;
                    }
                }
            }
        }
    });

    std::vector<std::uint8_t> types(cells, kVacuum);
    forEachSlot(tiles, [&](std::size_t slot) {
        const std::int32_t* nb = neighbourRow(topology, slot);
        for (int x = 0; x < kDim; ++x) {
            for (int y = 0; y < kDim; ++y) {
                for (int z = 0; z < kDim; ++z) {
                    const std::size_t self = slot * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                    if (!domain[self]) {
                        continue;
                    }
                    double sum = 0.;
                    for (int a = 0; a < 3; ++a) {
                        sum += weights[static_cast<std::size_t>(a)][self];
                        int q[3] = { x, y, z };
                        ++q[a];
                        const std::int64_t u = cellAt(nb, q[0], q[1], q[2]);
                        sum += weights[static_cast<std::size_t>(a)][static_cast<std::size_t>(u)];
                    }
                    types[self] = sum > 0. ? kFluid : kSolid;
                }
            }
        }
    });

    PyroPressureSystem system;
    system.cellTypes = std::move(types);
    system.faceWeights = std::move(weights);
    system.fixedFlux = std::move(fixedFlux);
    system.goals = std::move(goals);

    return system;
}

PyroMultigridSettings
pyroPressureMultigridSettings(const PyroPressureSettings& settings)
{
    PyroMultigridSettings mg;
    mg.walls = settings.walls;
    mg.maxLevels = settings.maxLevels;
    mg.smoothingSweeps = settings.smoothingSweeps;
    mg.coarsestSweeps = settings.coarsestSweeps;

    return mg;
}

PyroPressureStats
PyroPressureSolver::project(SparseTileField& field,
                            const PyroPressureSettings& settings)
{
    PyroPressureSystem system = pyroPressureSystem(field, settings);
    const SparseTileTopology& topology = field.velocityTopology();
    const std::size_t tiles = topology.tileCount();
    const std::size_t cells = tiles * kVoxels;
    const double hv = field.velocityVoxelSize();
    const std::vector<std::uint8_t>& types = system.cellTypes;
    const std::array<std::vector<float>, 3>& weights = system.faceWeights;
    const std::array<std::vector<float>, 3>& fixedFlux = system.fixedFlux;
    const std::vector<float>& goals = system.goals;

    // Divergence of the velocity as the faces will hold it, w u + (1 - w) u_solid.
    std::vector<float> rhs(cells, 0.f);
    const auto faceFlux = [&](int a, std::size_t i) {
        return weights[static_cast<std::size_t>(a)][i] * field.velocityData(a)[i] + fixedFlux[static_cast<std::size_t>(a)][i];
    };
    const double hv2 = hv * hv;
    forEachSlot(tiles, [&](std::size_t slot) {
        const std::int32_t* nb = neighbourRow(topology, slot);
        for (int x = 0; x < kDim; ++x) {
            for (int y = 0; y < kDim; ++y) {
                for (int z = 0; z < kDim; ++z) {
                    const std::size_t self = slot * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                    if (types[self] != kFluid) {
                        continue;
                    }
                    double flux = 0.;
                    for (int a = 0; a < 3; ++a) {
                        int q[3] = { x, y, z };
                        ++q[a];
                        const std::size_t u = static_cast<std::size_t>(cellAt(nb, q[0], q[1], q[2]));
                        flux += static_cast<double>(faceFlux(a, u)) - static_cast<double>(faceFlux(a, self));
                    }
                    rhs[self] = static_cast<float>(hv2 * goals[self] - hv * flux);
                }
            }
        }
    });

    _multigrid.build(topology, std::move(system.cellTypes), std::move(system.faceWeights), pyroPressureMultigridSettings(settings));
    const PyroMultigridLevel& level = _multigrid.level(0);

    const std::vector<float> original = rhs;
    PyroSolveSettings solve;
    solve.method = settings.method;
    solve.tolerance = std::max(0., settings.tolerance) * hv2;
    solve.maxIterations = settings.maxIterations;
    solve.aborted = settings.aborted;
    std::vector<float> phi;
    const PyroSolveStats solved = _multigrid.solve(rhs, phi, solve);

    PyroPressureStats stats;
    stats.iterations = solved.iterations;
    stats.residual = solved.residual / hv2;
    stats.converged = solved.converged;
    stats.removedNetDivergence = solved.removedNetSource;
    stats.fluidCells = level.fluidCells;

    const std::array<const std::vector<float>*, 3> w = { &level.faceWeights[0], &level.faceWeights[1], &level.faceWeights[2] };
    const std::uint8_t* cellTypes = level.cellTypes.data();
    for (int a = 0; a < 3; ++a) {
        float* u = field.velocityData(a);
        const std::vector<float>& wa = *w[static_cast<std::size_t>(a)];
        const std::vector<float>& fa = fixedFlux[static_cast<std::size_t>(a)];
        forEachSlot(tiles, [&](std::size_t slot) {
            const std::int32_t* nb = neighbourRow(topology, slot);
            for (int x = 0; x < kDim; ++x) {
                for (int y = 0; y < kDim; ++y) {
                    for (int z = 0; z < kDim; ++z) {
                        const std::size_t self = slot * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                        int q[3] = { x, y, z };
                        --q[a];
                        const std::int64_t below = cellAt(nb, q[0], q[1], q[2]);
                        const std::uint8_t tm = below >= 0 ? cellTypes[below] : kVacuum;
                        const std::uint8_t tc = cellTypes[self];
                        if (tc == kVacuum && tm == kVacuum) {
                            // Between vacuum cells only a closed wall gives a face weight 0. Its
                            // velocity is the wall's, so the next advection reads no flow from past it.
                            if (wa[self] == 0.f) {
                                u[self] = fa[self];
                            }
                            continue;
                        }
                        const float pc = tc == kFluid ? phi[self] : 0.f;
                        const float pm = tm == kFluid ? phi[static_cast<std::size_t>(below)] : 0.f;
                        u[self] = wa[self] * (u[self] - static_cast<float>((pc - pm) / hv)) + fa[self];
                    }
                }
            }
        });
    }

    std::vector<double> worst(tiles, 0.);
    forEachSlot(tiles, [&](std::size_t slot) {
        if (!level.tileHasFluid[slot]) {
            return;
        }
        const std::int32_t* nb = neighbourRow(topology, slot);
        double m = 0.;
        for (int x = 0; x < kDim; ++x) {
            for (int y = 0; y < kDim; ++y) {
                for (int z = 0; z < kDim; ++z) {
                    const std::size_t self = slot * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                    if (cellTypes[self] != kFluid) {
                        continue;
                    }
                    double div = 0.;
                    for (int a = 0; a < 3; ++a) {
                        int q[3] = { x, y, z };
                        ++q[a];
                        const std::size_t up = static_cast<std::size_t>(cellAt(nb, q[0], q[1], q[2]));
                        div += static_cast<double>(field.velocityData(a)[up]) - static_cast<double>(field.velocityData(a)[self]);
                    }
                    div /= hv;
                    const double removed = (static_cast<double>(original[self]) - static_cast<double>(rhs[self])) / hv2;
                    m = std::max(m, std::fabs(div - goals[self] + removed));
                }
            }
        }
        worst[slot] = m;
    });
    for (double m : worst) {
        stats.maxDivergence = std::max(stats.maxDivergence, m);
    }

    const double scale = settings.timeStep > 0. ? 1. / settings.timeStep : 1.;
    _pressure.assign(cells, 0.f);
    for (std::size_t i = 0; i < phi.size(); ++i) {
        _pressure[i] = static_cast<float>(phi[i] * scale);
    }

    return stats;
}

float
PyroPressureSolver::pressureAt(int i,
                               int j,
                               int k) const
{
    if (_multigrid.levelCount() == 0) {
        return 0.f;
    }
    const std::int32_t slot = _multigrid.level(0).topology.slotOf(sparseTileOfVoxel(i, j, k));
    if (slot < 0) {
        return 0.f;
    }

    return _pressure[static_cast<std::size_t>(slot) * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(i & kMask, j & kMask, k & kMask))];
}

PyroCellType
PyroPressureSolver::cellType(int i,
                             int j,
                             int k) const
{
    if (_multigrid.levelCount() == 0) {
        return PyroCellType::eVacuum;
    }
    const PyroMultigridLevel& level = _multigrid.level(0);
    const std::int32_t slot = level.topology.slotOf(sparseTileOfVoxel(i, j, k));
    if (slot < 0) {
        return PyroCellType::eVacuum;
    }

    return static_cast<PyroCellType>(level.cellTypes[static_cast<std::size_t>(slot) * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(i & kMask, j & kMask, k & kMask))]);
}

NATRON_NAMESPACE_EXIT
