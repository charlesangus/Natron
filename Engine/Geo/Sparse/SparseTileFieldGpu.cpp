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

#include "SparseTileFieldGpu.h"

#ifdef NATRON_HAVE_GPU

#include <algorithm>
#include <array>
#include <string>
#include <type_traits>

#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::uint64_t kTileFloats = static_cast<std::uint64_t>(kSparseTileVoxels);
constexpr std::uint64_t kCoordBytes = sizeof(SparseTileCoord);
constexpr std::uint64_t kNeighbourBytes = kSparseTileNeighbourCount * sizeof(std::int32_t);
// A lattice without tiles still binds a buffer; Vulkan refuses zero-sized ones.
constexpr std::uint64_t kMinBufferBytes = 16;

// scan_compact.slang's constants and ScanParams.
constexpr std::uint32_t kScanThreads = 256;
constexpr std::uint32_t kScanBlock = 512;
// The least maxComputeWorkGroupCount[0] Vulkan allows; groups past it continue along y.
constexpr std::uint64_t kMaxGroupsX = 65535;
constexpr std::uint32_t kMaxCompactCount = 1u << 31;

struct ScanParams {
    std::uint32_t count = 0;
    std::uint32_t fromFlags = 0;
    std::uint32_t srcOffset = 0;
    std::uint32_t dstOffset = 0;
    std::uint32_t sumsOffset = 0;
    std::uint32_t groupsX = 0;
};

static_assert(std::is_trivially_copyable<ScanParams>::value, "pushed to the GPU");
static_assert(sizeof(ScanParams) == 24, "must match scan_compact.slang");

struct HostArray {
    const void* data = nullptr;
    std::uint64_t bytes = 0;
    gpu::GpuBufferHandle* handle = nullptr;
};

gpu::GpuStatus
outOfDeviceMemory(const std::string& message)
{
    return { VK_ERROR_OUT_OF_DEVICE_MEMORY, "SparseTileFieldGpu: " + message };
}

gpu::GpuStatus
failure(const std::string& message)
{
    return { VK_ERROR_INITIALIZATION_FAILED, message };
}

std::array<std::uint32_t, 3>
groupGrid(std::uint64_t groups,
          std::uint32_t threadsPerGroup,
          std::uint32_t* groupsX)
{
    const std::uint64_t x = std::min(groups, kMaxGroupsX);
    *groupsX = static_cast<std::uint32_t>(x);
    const std::uint64_t y = (groups + x - 1) / x;

    return { static_cast<std::uint32_t>(x) * threadsPerGroup, static_cast<std::uint32_t>(y), 1u };
}

std::uint64_t
ceilDiv(std::uint64_t a,
        std::uint64_t b)
{
    return (a + b - 1) / b;
}

} // anonymous namespace

std::uint64_t
SparseTileFieldGpu::deviceBytes(const SparseTileField& field)
{
    const std::uint64_t tiles = field.tileCount();
    const std::uint64_t velocityTiles = field.velocityTileCount();
    const std::uint64_t scalarFloats = tiles * kTileFloats * static_cast<std::uint64_t>(field.scalarFieldCount());
    const std::uint64_t vectorFloats = tiles * kTileFloats * 3 * static_cast<std::uint64_t>(field.vectorFieldCount());
    const std::uint64_t velocityFloats = velocityTiles * kTileFloats * 3 * (1 + static_cast<std::uint64_t>(field.staggeredFieldCount()));

    return (tiles + velocityTiles) * (kCoordBytes + kNeighbourBytes) + (scalarFloats + vectorFloats + velocityFloats) * sizeof(float);
}

bool
SparseTileFieldGpu::isOutOfDeviceMemory(const gpu::GpuStatus& status)
{
    return status.result == VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

void
SparseTileFieldGpu::release()
{
    _tileCount = 0;
    _velocityTileCount = 0;
    _topologyIdentity = 0;
    _velocityTopologyIdentity = 0;
    _geometry = SparseTileGpuGeometry();
    _coords = gpu::GpuBufferHandle();
    _neighbours = gpu::GpuBufferHandle();
    _velocityCoords = gpu::GpuBufferHandle();
    _velocityNeighbours = gpu::GpuBufferHandle();
    _scalars.clear();
    _vectors.clear();
    for (gpu::GpuBufferHandle& h : _velocity) {
        h = gpu::GpuBufferHandle();
    }
    _staggered.clear();
}

gpu::GpuStatus
SparseTileFieldGpu::upload(gpu::GpuRuntime& runtime,
                           const SparseTileField& field)
{
    release();

    const std::uint64_t tiles = field.tileCount();
    const std::uint64_t velocityTiles = field.velocityTileCount();
    if ((tiles > 0xFFFFFFFFull) || (velocityTiles > 0xFFFFFFFFull)) {
        return outOfDeviceMemory("more tiles than 32-bit slots address");
    }
    _scalars.resize(static_cast<std::size_t>(field.scalarFieldCount()));
    _vectors.resize(static_cast<std::size_t>(field.vectorFieldCount()));
    _staggered.resize(static_cast<std::size_t>(field.staggeredFieldCount()) * 3);

    std::vector<HostArray> arrays;
    arrays.push_back({ field.topology().coords().data(), tiles * kCoordBytes, &_coords });
    arrays.push_back({ field.topology().neighbours().data(), tiles * kNeighbourBytes, &_neighbours });
    arrays.push_back({ field.velocityTopology().coords().data(), velocityTiles * kCoordBytes, &_velocityCoords });
    arrays.push_back({ field.velocityTopology().neighbours().data(), velocityTiles * kNeighbourBytes, &_velocityNeighbours });
    for (int f = 0; f < field.scalarFieldCount(); ++f) {
        arrays.push_back({ field.scalarData(f), tiles * kTileFloats * sizeof(float), &_scalars[static_cast<std::size_t>(f)] });
    }
    for (int f = 0; f < field.vectorFieldCount(); ++f) {
        arrays.push_back({ field.vectorData(f), tiles * kTileFloats * 3 * sizeof(float), &_vectors[static_cast<std::size_t>(f)] });
    }
    for (int a = 0; a < 3; ++a) {
        arrays.push_back({ field.velocityData(a), velocityTiles * kTileFloats * sizeof(float), &_velocity[a] });
    }
    for (int f = 0; f < field.staggeredFieldCount(); ++f) {
        for (int a = 0; a < 3; ++a) {
            arrays.push_back({ field.staggeredData(f, a), velocityTiles * kTileFloats * sizeof(float), &_staggered[static_cast<std::size_t>(f) * 3 + static_cast<std::size_t>(a)] });
        }
    }

    // Refused up front rather than by the pool, whose refusal of a single request lowers the runtime's
    // budget as if the device had run out.
    const std::uint64_t bindable = runtime.device().info().maxStorageBufferRange;
    std::uint64_t total = 0;
    for (const HostArray& a : arrays) {
        if (a.bytes > bindable) {
            release();

            return outOfDeviceMemory("an array of " + std::to_string(a.bytes) + " bytes exceeds the " + std::to_string(bindable)
                                     + "-byte storage buffer range");
        }
        total += std::max(a.bytes, kMinBufferBytes);
    }
    const std::uint64_t budget = runtime.pool().budget();
    if (total > budget) {
        release();

        return outOfDeviceMemory(std::to_string(total) + " bytes exceed the GPU memory budget of " + std::to_string(budget) + " bytes");
    }

    for (const HostArray& a : arrays) {
        gpu::GpuStatus s = runtime.acquire(std::max(a.bytes, kMinBufferBytes), *a.handle);
        if (!s) {
            release();

            return s;
        }
    }

    std::vector<gpu::TimelineValue> pending;
    gpu::GpuStatus status;
    for (const HostArray& a : arrays) {
        if (a.bytes == 0) {
            continue;
        }
        gpu::TimelineValue done;
        const gpu::HostRange range { const_cast<void*>(a.data), a.bytes };
        status = runtime.upload(range, a.handle->buffer(), 0, done);
        if (!status) {
            break;
        }
        pending.push_back(done);
    }
    for (const gpu::TimelineValue& done : pending) {
        const gpu::GpuStatus waited = runtime.wait(done);
        if (status && !waited) {
            status = waited;
        }
    }
    if (!status) {
        release();

        return status;
    }

    _tileCount = static_cast<std::uint32_t>(tiles);
    _velocityTileCount = static_cast<std::uint32_t>(velocityTiles);
    _topologyIdentity = field.topology().identity();
    _velocityTopologyIdentity = field.velocityTopology().identity();
    _geometry.originX = static_cast<float>(field.origin()[0]);
    _geometry.originY = static_cast<float>(field.origin()[1]);
    _geometry.originZ = static_cast<float>(field.origin()[2]);
    _geometry.voxelSize = static_cast<float>(field.voxelSize());
    _geometry.velocityVoxelSize = static_cast<float>(field.velocityVoxelSize());

    return {};
}

gpu::GpuStatus
SparseTileFieldGpu::download(gpu::GpuRuntime& runtime,
                             SparseTileField& field) const
{
    if (!isUploaded()) {
        return failure("SparseTileFieldGpu::download: nothing uploaded");
    }
    if ((field.tileCount() != _tileCount) || (field.velocityTileCount() != _velocityTileCount)
        || (field.topology().identity() != _topologyIdentity) || (field.velocityTopology().identity() != _velocityTopologyIdentity)
        || (field.scalarFieldCount() != scalarFieldCount()) || (field.vectorFieldCount() != vectorFieldCount())
        || (field.staggeredFieldCount() != staggeredFieldCount())) {
        return failure("SparseTileFieldGpu::download: the field's topology or fields differ from the upload's");
    }

    const std::uint64_t tiles = _tileCount;
    const std::uint64_t velocityTiles = _velocityTileCount;
    std::vector<HostArray> arrays;
    for (int f = 0; f < scalarFieldCount(); ++f) {
        arrays.push_back({ field.scalarData(f), tiles * kTileFloats * sizeof(float), const_cast<gpu::GpuBufferHandle*>(&_scalars[static_cast<std::size_t>(f)]) });
    }
    for (int f = 0; f < vectorFieldCount(); ++f) {
        arrays.push_back({ field.vectorData(f), tiles * kTileFloats * 3 * sizeof(float), const_cast<gpu::GpuBufferHandle*>(&_vectors[static_cast<std::size_t>(f)]) });
    }
    for (int a = 0; a < 3; ++a) {
        arrays.push_back({ field.velocityData(a), velocityTiles * kTileFloats * sizeof(float), const_cast<gpu::GpuBufferHandle*>(&_velocity[a]) });
    }
    for (int f = 0; f < staggeredFieldCount(); ++f) {
        for (int a = 0; a < 3; ++a) {
            arrays.push_back({ field.staggeredData(f, a), velocityTiles * kTileFloats * sizeof(float),
                               const_cast<gpu::GpuBufferHandle*>(&_staggered[static_cast<std::size_t>(f) * 3 + static_cast<std::size_t>(a)]) });
        }
    }

    std::vector<gpu::TimelineValue> pending;
    gpu::GpuStatus status;
    for (const HostArray& a : arrays) {
        if (a.bytes == 0) {
            continue;
        }
        gpu::TimelineValue done;
        const gpu::HostRange range { const_cast<void*>(a.data), a.bytes };
        status = runtime.download(a.handle->buffer(), 0, range, done);
        if (!status) {
            break;
        }
        pending.push_back(done);
    }
    for (const gpu::TimelineValue& done : pending) {
        const gpu::GpuStatus waited = runtime.wait(done);
        if (status && !waited) {
            status = waited;
        }
    }

    return status;
}

gpu::GpuStatus
sparseTileCompact(gpu::GpuRecordContext& ctx,
                  const gpu::GpuBuffer& flags,
                  std::uint32_t count,
                  const gpu::GpuBuffer& indices,
                  const gpu::GpuBuffer& activeCount)
{
    if (activeCount.size() < sizeof(std::uint32_t)) {
        return failure("sparseTileCompact: the count buffer holds no word");
    }
    if (count == 0) {
        return ctx.fillBuffer(activeCount, sizeof(std::uint32_t), 0u);
    }
    if (count >= kMaxCompactCount) {
        return failure("sparseTileCompact: " + std::to_string(count) + " flags exceed the 2^31 the 32-bit prefix sums address");
    }
    const std::uint64_t words = static_cast<std::uint64_t>(count) * sizeof(std::uint32_t);
    if ((flags.size() < words) || (indices.size() < words)) {
        return failure("sparseTileCompact: the flag or index buffer holds fewer than " + std::to_string(count) + " words");
    }

    // Level k + 1 holds the block totals of level k; the last level fits one block, and its total
    // takes the word after it.
    std::vector<std::uint32_t> sizes { count };
    while (sizes.back() > kScanBlock) {
        sizes.push_back(static_cast<std::uint32_t>(ceilDiv(sizes.back(), kScanBlock)));
    }
    std::vector<std::uint32_t> offsets;
    std::uint64_t total = 0;
    for (std::uint32_t s : sizes) {
        offsets.push_back(static_cast<std::uint32_t>(total));
        total += s;
    }
    const std::uint32_t topTotal = static_cast<std::uint32_t>(total);
    total += 1;

    gpu::GpuBuffer* work = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(total * sizeof(std::uint32_t), work); !s) {
        return s;
    }
    ctx.computeBarrier();

    for (std::size_t k = 0; k < sizes.size(); ++k) {
        ScanParams p;
        p.count = sizes[k];
        p.fromFlags = (k == 0) ? 1u : 0u;
        p.srcOffset = offsets[k];
        p.dstOffset = offsets[k];
        p.sumsOffset = (k + 1 < sizes.size()) ? offsets[k + 1] : topTotal;
        const std::array<std::uint32_t, 3> threads = groupGrid(ceilDiv(sizes[k], kScanBlock), kScanThreads, &p.groupsX);
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::scan_compact_blocks, { &flags, work, &indices, &activeCount }, p, threads); !s) {
            return s;
        }
        ctx.computeBarrier();
    }

    for (std::size_t k = sizes.size() - 1; k-- > 0;) {
        ScanParams p;
        p.count = sizes[k];
        p.dstOffset = offsets[k];
        p.sumsOffset = offsets[k + 1];
        const std::array<std::uint32_t, 3> threads = groupGrid(ceilDiv(sizes[k], kScanThreads), kScanThreads, &p.groupsX);
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::scan_compact_add, { &flags, work, &indices, &activeCount }, p, threads); !s) {
            return s;
        }
        ctx.computeBarrier();
    }

    ScanParams p;
    p.count = count;
    p.dstOffset = offsets[0];
    const std::array<std::uint32_t, 3> threads = groupGrid(ceilDiv(count, kScanThreads), kScanThreads, &p.groupsX);
    if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::scan_compact_scatter, { &flags, work, &indices, &activeCount }, p, threads); !s) {
        return s;
    }
    ctx.computeBarrier();

    return {};
}

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU
