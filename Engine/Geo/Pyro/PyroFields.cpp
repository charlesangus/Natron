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

#include "PyroFields.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#ifdef NATRON_HAVE_GPU
#include <algorithm>
#include <type_traits>

#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::size_t kVoxels = static_cast<std::size_t>(kSparseTileVoxels);

} // anonymous namespace

void
pyroCalculateSpeed(SparseTileField& field)
{
    const int speed = field.scalarFieldIndex(kPyroSpeedField);
    if (speed < 0) {
        return;
    }
    float* out = field.scalarData(speed);
    const SparseTileTopology& topology = field.topology();
    field.forEachTile([&](std::int32_t slot) {
        const SparseTileCoord& tile = topology.coordOf(slot);
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const SparseTileVec3d index = { static_cast<double>(tile.x * kSparseTileDim + x),
                                                    static_cast<double>(tile.y * kSparseTileDim + y),
                                                    static_cast<double>(tile.z * kSparseTileDim + z) };
                    const SparseTileVec3f v = field.sampleVelocity(field.indexToWorld(index));
                    const std::size_t at = static_cast<std::size_t>(slot) * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                    out[at] = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                }
            }
        }
    });
}

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;

struct PyroFieldsSpeedParams {
    std::uint32_t tiles = 0;
    std::uint32_t velocityTiles = 0;
    std::uint32_t groupsX = 0;
    float latticeScale = 1.f;
    float backgroundX = 0.f;
    float backgroundY = 0.f;
    float backgroundZ = 0.f;
};

static_assert(std::is_trivially_copyable<PyroFieldsSpeedParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroFieldsSpeedParams) == 28, "must match pyro_fields_speed.slang");

std::array<std::uint32_t, 3>
groupGrid(std::uint64_t cells,
          std::uint32_t* groupsX)
{
    const std::uint64_t groups = std::max<std::uint64_t>((cells + kThreads - 1) / kThreads, 1);
    const std::uint64_t x = std::min(groups, kMaxGroupsX);
    *groupsX = static_cast<std::uint32_t>(x);
    const std::uint64_t y = (groups + x - 1) / x;

    return { static_cast<std::uint32_t>(x) * kThreads, static_cast<std::uint32_t>(y), 1u };
}

} // anonymous namespace

gpu::GpuStatus
pyroCalculateSpeedGpu(gpu::GpuRecordContext& ctx,
                      const SparseTileField& field,
                      SparseTileFieldGpu& device)
{
    const int speed = field.scalarFieldIndex(kPyroSpeedField);
    if ((speed < 0) || (device.tileCount() == 0)) {
        return {};
    }
    PyroFieldsSpeedParams p;
    p.tiles = device.tileCount();
    p.velocityTiles = device.velocityTileCount();
    p.latticeScale = static_cast<float>(field.velocityVoxelScale());
    const SparseTileVec3f background = field.velocityBackground();
    p.backgroundX = background[0];
    p.backgroundY = background[1];
    p.backgroundZ = background[2];
    const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.tiles) * kVoxels, &p.groupsX);
    if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_fields_speed,
                                        { &device.coords(), &device.velocityCoords(), &device.velocityNeighbours(),
                                          &device.velocityData(0), &device.velocityData(1), &device.velocityData(2),
                                          &device.scalarData(speed) },
                                        p, threads);
        !s) {
        return s;
    }
    ctx.computeBarrier();

    return {};
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
