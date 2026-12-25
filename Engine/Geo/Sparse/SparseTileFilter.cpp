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

#include "SparseTileFilter.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <thread>
#include <utility>

#ifdef NATRON_HAVE_GPU
#include <span>
#include <type_traits>

#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::size_t kVoxels = static_cast<std::size_t>(kSparseTileVoxels);

const char*
blurProblem(const SparseTileBlurSettings& s)
{
    for (double r : s.radius) {
        if (!std::isfinite(r) || (r < 0.)) {
            return "The filter radius must be finite and not negative.";
        }
        if (r > kSparseTileFilterMaxRadius) {
            return "The filter radius is past 1048576 voxels.";
        }
    }
    if (s.iterations < 0) {
        return "The filter iterations cannot be negative.";
    }

    return nullptr;
}

const char*
sharpenProblem(const SparseTileSharpenSettings& s)
{
    if (const char* p = blurProblem(s.blur)) {
        return p;
    }
    if (!std::isfinite(s.amount)) {
        return "The sharpening amount must be finite.";
    }
    if (!std::isfinite(s.threshold) || (s.threshold < 0.)) {
        return "The sharpening threshold must be finite and not negative.";
    }

    return nullptr;
}

const char*
strideProblem(int stride)
{
    return ((stride == 1) || (stride == 3)) ? nullptr : "The filter stride must be 1 or 3.";
}

std::array<std::vector<float>, 3>
axisWeights(const SparseTileBlurSettings& s)
{
    return { sparseTileFilterWeights(s.kernel, s.radius[0]), sparseTileFilterWeights(s.kernel, s.radius[1]),
             sparseTileFilterWeights(s.kernel, s.radius[2]) };
}

// The slot of the tile @p hop tiles along @p axis from @p tile, in @p slot; -1 when it is inactive
// or past the representable tiles.
std::int32_t
tileSlot(const SparseTileTopology& topology,
         std::int32_t slot,
         const SparseTileCoord& tile,
         int axis,
         int hop)
{
    if ((hop >= -1) && (hop <= 1)) {
        int d[3] = { 0, 0, 0 };
        d[axis] = hop;

        return topology.neighbour(slot, d[0], d[1], d[2]);
    }
    std::int64_t c[3] = { tile.x, tile.y, tile.z };
    c[axis] += hop;
    if (!sparseTileCoordRepresentable(c[axis])) {
        return -1;
    }

    return topology.slotOf({ static_cast<std::int32_t>(c[0]), static_cast<std::int32_t>(c[1]), static_cast<std::int32_t>(c[2]) });
}

void
forEachLatticeTile(const SparseTileField& field,
                   bool velocity,
                   const std::function<void(std::int32_t slot)>& body)
{
    if (velocity) {
        field.forEachVelocityTile(body);
    } else {
        field.forEachTile(body);
    }
}

std::size_t
latticeTiles(const SparseTileField& field,
             bool velocity)
{
    return velocity ? field.velocityTileCount() : field.tileCount();
}

// Pool threads may not see the render state the check reads, so only the starting thread runs it
// and the others stop on the flag it raises.
class AbortPoll {
public:
    explicit AbortPoll(const SparseTileAbortCheck& check)
        : _check(check)
        , _caller(std::this_thread::get_id())
    {
    }

    bool stopped()
    {
        if (_stopped.load(std::memory_order_relaxed)) {
            return true;
        }
        if (_check && (std::this_thread::get_id() == _caller) && _check()) {
            _stopped.store(true, std::memory_order_relaxed);

            return true;
        }

        return false;
    }

private:
    const SparseTileAbortCheck& _check;
    const std::thread::id _caller;
    std::atomic<bool> _stopped { false };
};

void
blurPass(const SparseTileField& field,
         bool velocity,
         const float* in,
         float* out,
         int stride,
         const float* background,
         int axis,
         const std::vector<float>& weights,
         AbortPoll& poll)
{
    const SparseTileTopology& topology = velocity ? field.velocityTopology() : field.topology();
    const int n = (static_cast<int>(weights.size()) - 1) / 2;
    const std::size_t width = static_cast<std::size_t>(stride);
    forEachLatticeTile(field, velocity, [&](std::int32_t slot) {
        if (poll.stopped()) {
            return;
        }
        const SparseTileCoord tile = topology.coordOf(slot);
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const int local[3] = { x, y, z };
                    const int base = local[axis];
                    const std::size_t self = static_cast<std::size_t>(slot) * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                    for (std::size_t c = 0; c < width; ++c) {
                        float sum = 0.f;
                        int lastHop = INT_MAX;
                        std::int32_t current = -1;
                        for (int d = -n; d <= n; ++d) {
                            const int t = base + d;
                            const int hop = t >> kSparseTileLog2;
                            if (hop != lastHop) {
                                current = tileSlot(topology, slot, tile, axis, hop);
                                lastHop = hop;
                            }
                            float v = background[c];
                            if (current >= 0) {
                                int q[3] = { x, y, z };
                                q[axis] = t & (kSparseTileDim - 1);
                                const std::size_t at = static_cast<std::size_t>(current) * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(q[0], q[1], q[2]));
                                v = in[at * width + c];
                            }
                            sum = sum + weights[static_cast<std::size_t>(d + n)] * v;
                        }
                        out[self * width + c] = sum;
                    }
                }
            }
        }
    });
}

bool
blurOnce(const SparseTileField& field,
         bool velocity,
         float* data,
         int stride,
         const float* background,
         const std::array<std::vector<float>, 3>& weights,
         std::vector<float>& scratch,
         AbortPoll& poll)
{
    const std::size_t count = latticeTiles(field, velocity) * kVoxels * static_cast<std::size_t>(stride);
    scratch.resize(count);
    float* src = data;
    float* dst = scratch.data();
    for (int axis = 0; axis < 3; ++axis) {
        if (weights[static_cast<std::size_t>(axis)].size() <= 1) {
            continue;
        }
        if (poll.stopped()) {
            return false;
        }
        blurPass(field, velocity, src, dst, stride, background, axis, weights[static_cast<std::size_t>(axis)], poll);
        if (poll.stopped()) {
            return false;
        }
        std::swap(src, dst);
    }
    if (src != data) {
        std::copy(src, src + count, data);
    }

    return true;
}

} // anonymous namespace

void
sparseTileValidateBlur(const SparseTileBlurSettings& settings)
{
    if (const char* p = blurProblem(settings)) {
        throw std::invalid_argument(p);
    }
}

void
sparseTileValidateSharpen(const SparseTileSharpenSettings& settings)
{
    if (const char* p = sharpenProblem(settings)) {
        throw std::invalid_argument(p);
    }
}

std::vector<float>
sparseTileFilterWeights(SparseTileFilterKernel kernel,
                        double radius)
{
    if (!(radius > 0.) || !std::isfinite(radius)) {
        return { 1.f };
    }
    const int n = static_cast<int>(std::ceil(radius));
    const double sigma = radius / 3.;
    std::vector<double> w(static_cast<std::size_t>(2 * n + 1));
    double total = 0.;
    for (int d = -n; d <= n; ++d) {
        const double ad = std::abs(static_cast<double>(d));
        double v = 0.;
        if (kernel == SparseTileFilterKernel::eBox) {
            v = (d == 0) ? 1. : std::min(1., radius - ad + 1.);
        } else {
            v = std::exp(-ad * ad / (2. * sigma * sigma));
        }
        w[static_cast<std::size_t>(d + n)] = v;
        total += v;
    }
    std::vector<float> out(w.size());
    for (std::size_t i = 0; i < w.size(); ++i) {
        out[i] = static_cast<float>(w[i] / total);
    }

    return out;
}

std::array<int, 3>
sparseTileFilterReach(const SparseTileBlurSettings& settings)
{
    sparseTileValidateBlur(settings);
    std::array<int, 3> reach = { 0, 0, 0 };
    for (std::size_t a = 0; a < 3; ++a) {
        const std::int64_t r = static_cast<std::int64_t>(std::ceil(settings.radius[a])) * settings.iterations;
        reach[a] = static_cast<int>(std::min<std::int64_t>(r, INT_MAX));
    }

    return reach;
}

bool
sparseTileBlur(const SparseTileField& field,
               bool velocity,
               float* data,
               int stride,
               const float* background,
               const SparseTileBlurSettings& settings,
               const SparseTileAbortCheck& aborted)
{
    sparseTileValidateBlur(settings);
    if (const char* p = strideProblem(stride)) {
        throw std::invalid_argument(p);
    }
    AbortPoll poll(aborted);
    if (poll.stopped()) {
        return false;
    }
    if (latticeTiles(field, velocity) == 0) {
        return true;
    }
    const std::array<std::vector<float>, 3> weights = axisWeights(settings);
    std::vector<float> scratch;
    for (int i = 0; i < settings.iterations; ++i) {
        if (!blurOnce(field, velocity, data, stride, background, weights, scratch, poll)) {
            return false;
        }
    }

    return true;
}

bool
sparseTileSharpen(const SparseTileField& field,
                  bool velocity,
                  float* data,
                  int stride,
                  const float* background,
                  const SparseTileSharpenSettings& settings,
                  const SparseTileAbortCheck& aborted)
{
    sparseTileValidateSharpen(settings);
    if (const char* p = strideProblem(stride)) {
        throw std::invalid_argument(p);
    }
    AbortPoll poll(aborted);
    if (poll.stopped()) {
        return false;
    }
    const std::size_t tiles = latticeTiles(field, velocity);
    if (tiles == 0) {
        return true;
    }
    const std::array<std::vector<float>, 3> weights = axisWeights(settings.blur);
    const float amount = static_cast<float>(settings.amount);
    const float threshold = static_cast<float>(settings.threshold);
    const float threshold2 = threshold * threshold;
    const std::size_t width = static_cast<std::size_t>(stride);
    const std::size_t count = tiles * kVoxels * width;
    std::vector<float> blurred;
    std::vector<float> scratch;
    for (int i = 0; i < settings.blur.iterations; ++i) {
        blurred.assign(data, data + count);
        if (!blurOnce(field, velocity, blurred.data(), stride, background, weights, scratch, poll)) {
            return false;
        }
        forEachLatticeTile(field, velocity, [&](std::int32_t slot) {
            if (poll.stopped()) {
                return;
            }
            const std::size_t begin = static_cast<std::size_t>(slot) * kVoxels;
            for (std::size_t v = begin; v < begin + kVoxels; ++v) {
                const std::size_t at = v * width;
                const float d0 = data[at] - blurred[at];
                float d1 = 0.f;
                float d2 = 0.f;
                float length2 = d0 * d0;
                if (width == 3) {
                    d1 = data[at + 1] - blurred[at + 1];
                    d2 = data[at + 2] - blurred[at + 2];
                    length2 = length2 + d1 * d1;
                    length2 = length2 + d2 * d2;
                }
                if (!(length2 > threshold2)) {
                    continue;
                }
                data[at] = data[at] + amount * d0;
                if (width == 3) {
                    data[at + 1] = data[at + 1] + amount * d1;
                    data[at + 2] = data[at + 2] + amount * d2;
                }
            }
        });
        if (poll.stopped()) {
            return false;
        }
    }

    return true;
}

void
sparseTileBlurScalar(SparseTileField& field,
                     int fieldIndex,
                     const SparseTileBlurSettings& settings)
{
    const float background = field.scalarBackground(fieldIndex);
    sparseTileBlur(field, false, field.scalarData(fieldIndex), 1, &background, settings);
}

void
sparseTileBlurVector(SparseTileField& field,
                     int fieldIndex,
                     const SparseTileBlurSettings& settings)
{
    const SparseTileVec3f background = field.vectorBackground(fieldIndex);
    sparseTileBlur(field, false, field.vectorData(fieldIndex), 3, background.data(), settings);
}

void
sparseTileBlurVelocity(SparseTileField& field,
                       int axis,
                       const SparseTileBlurSettings& settings)
{
    const float background = field.velocityBackground()[static_cast<std::size_t>(axis)];
    sparseTileBlur(field, true, field.velocityData(axis), 1, &background, settings);
}

void
sparseTileSharpenScalar(SparseTileField& field,
                        int fieldIndex,
                        const SparseTileSharpenSettings& settings)
{
    const float background = field.scalarBackground(fieldIndex);
    sparseTileSharpen(field, false, field.scalarData(fieldIndex), 1, &background, settings);
}

void
sparseTileSharpenVector(SparseTileField& field,
                        int fieldIndex,
                        const SparseTileSharpenSettings& settings)
{
    const SparseTileVec3f background = field.vectorBackground(fieldIndex);
    sparseTileSharpen(field, false, field.vectorData(fieldIndex), 3, background.data(), settings);
}

void
sparseTileSharpenVelocity(SparseTileField& field,
                          int axis,
                          const SparseTileSharpenSettings& settings)
{
    const float background = field.velocityBackground()[static_cast<std::size_t>(axis)];
    sparseTileSharpen(field, true, field.velocityData(axis), 1, &background, settings);
}

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;
// Vulkan refuses zero-sized buffers.
constexpr std::uint64_t kMinBufferBytes = 16;
// GpuRecordContext::updateBuffer takes at most this many bytes at a time.
constexpr std::size_t kUpdateChunkBytes = 65536;

// sparse_filter.slang's SparseFilterPush; 4-byte members only, so no padding.
struct SparseFilterPush {
    std::uint32_t tiles = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t stride = 1;
    std::uint32_t axis = 0;
    std::int32_t taps = 0;
    std::uint32_t weightOffset = 0;
    float background0 = 0.f;
    float background1 = 0.f;
    float background2 = 0.f;
    float amount = 0.f;
    float threshold2 = 0.f;
    std::uint32_t pad = 0;
};

static_assert(std::is_trivially_copyable<SparseFilterPush>::value, "pushed to the GPU");
static_assert(sizeof(SparseFilterPush) == 48, "must match sparse_filter.slang");

gpu::GpuStatus
invalid(const char* message)
{
    gpu::GpuStatus s;
    s.result = VK_ERROR_INITIALIZATION_FAILED;
    s.message = message;

    return s;
}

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

struct GpuLattice {
    const gpu::GpuBuffer* coords = nullptr;
    const gpu::GpuBuffer* neighbours = nullptr;
    std::uint32_t tiles = 0;
};

GpuLattice
latticeOf(const SparseTileFieldGpu& device,
          bool velocity)
{
    GpuLattice l;
    l.coords = velocity ? &device.velocityCoords() : &device.coords();
    l.neighbours = velocity ? &device.velocityNeighbours() : &device.neighbours();
    l.tiles = velocity ? device.velocityTileCount() : device.tileCount();

    return l;
}

struct GpuWeights {
    gpu::GpuBuffer* buffer = nullptr;
    std::array<std::uint32_t, 3> offset = { 0, 0, 0 };
    std::array<std::int32_t, 3> taps = { 0, 0, 0 };
};

gpu::GpuStatus
uploadWeights(gpu::GpuRecordContext& ctx,
              const SparseTileBlurSettings& settings,
              GpuWeights& out)
{
    const std::array<std::vector<float>, 3> weights = axisWeights(settings);
    std::vector<float> packed;
    for (std::size_t a = 0; a < 3; ++a) {
        out.offset[a] = static_cast<std::uint32_t>(packed.size());
        out.taps[a] = (static_cast<std::int32_t>(weights[a].size()) - 1) / 2;
        packed.insert(packed.end(), weights[a].begin(), weights[a].end());
    }
    const std::uint64_t bytes = std::max<std::uint64_t>(packed.size() * sizeof(float), kMinBufferBytes);
    if (gpu::GpuStatus s = ctx.scratch(bytes, out.buffer); !s) {
        return s;
    }

    const std::span<const std::byte> all = std::as_bytes(std::span<const float>(packed));
    for (std::size_t offset = 0; offset < all.size(); offset += kUpdateChunkBytes) {
        const std::size_t size = std::min(kUpdateChunkBytes, all.size() - offset);
        if (gpu::GpuStatus s = ctx.updateBuffer(*out.buffer, offset, all.subspan(offset, size)); !s) {
            return s;
        }
    }

    return {};
}

SparseFilterPush
basePush(const GpuLattice& lattice,
         int stride,
         const float* background)
{
    SparseFilterPush p;
    p.tiles = lattice.tiles;
    p.stride = static_cast<std::uint32_t>(stride);
    p.background0 = background[0];
    p.background1 = (stride == 3) ? background[1] : 0.f;
    p.background2 = (stride == 3) ? background[2] : 0.f;

    return p;
}

gpu::GpuStatus
recordBlurOnce(gpu::GpuRecordContext& ctx,
               const GpuLattice& lattice,
               const GpuWeights& weights,
               const gpu::GpuBuffer& data,
               const gpu::GpuBuffer& a,
               const gpu::GpuBuffer& b,
               int stride,
               const float* background,
               std::uint64_t bytes)
{
    const gpu::GpuBuffer* src = &data;
    for (std::uint32_t axis = 0; axis < 3; ++axis) {
        if (weights.taps[axis] == 0) {
            continue;
        }
        const gpu::GpuBuffer* dst = (src == &a) ? &b : &a;
        SparseFilterPush p = basePush(lattice, stride, background);
        p.axis = axis;
        p.taps = weights.taps[axis];
        p.weightOffset = weights.offset[axis];
        const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.tiles) * kVoxels * static_cast<std::uint64_t>(stride), &p.groupsX);
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::sparse_filter_pass,
                                            { lattice.coords, lattice.neighbours, weights.buffer, src, dst }, p, threads);
            !s) {
            return s;
        }
        ctx.computeBarrier();
        src = dst;
    }
    if (src != &data) {
        return ctx.copyBuffer(*src, 0, data, 0, bytes);
    }

    return {};
}

} // anonymous namespace

gpu::GpuStatus
sparseTileBlurGpu(gpu::GpuRecordContext& ctx,
                  const SparseTileFieldGpu& device,
                  bool velocity,
                  const gpu::GpuBuffer& data,
                  int stride,
                  const float* background,
                  const SparseTileBlurSettings& settings)
{
    if (const char* p = blurProblem(settings)) {
        return invalid(p);
    }
    if (const char* p = strideProblem(stride)) {
        return invalid(p);
    }
    const GpuLattice lattice = latticeOf(device, velocity);
    if ((lattice.tiles == 0) || (settings.iterations == 0)) {
        return {};
    }
    const std::uint64_t bytes = static_cast<std::uint64_t>(lattice.tiles) * kVoxels * static_cast<std::uint64_t>(stride) * sizeof(float);
    gpu::GpuBuffer* a = nullptr;
    gpu::GpuBuffer* b = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(bytes, a); !s) {
        return s;
    }
    if (gpu::GpuStatus s = ctx.scratch(bytes, b); !s) {
        return s;
    }

    return sparseTileBlurGpu(ctx, device, velocity, data, stride, background, settings, *a, *b);
}

gpu::GpuStatus
sparseTileBlurGpu(gpu::GpuRecordContext& ctx,
                  const SparseTileFieldGpu& device,
                  bool velocity,
                  const gpu::GpuBuffer& data,
                  int stride,
                  const float* background,
                  const SparseTileBlurSettings& settings,
                  const gpu::GpuBuffer& a,
                  const gpu::GpuBuffer& b)
{
    if (const char* p = blurProblem(settings)) {
        return invalid(p);
    }
    if (const char* p = strideProblem(stride)) {
        return invalid(p);
    }
    const GpuLattice lattice = latticeOf(device, velocity);
    if ((lattice.tiles == 0) || (settings.iterations == 0)) {
        return {};
    }
    GpuWeights weights;
    if (gpu::GpuStatus s = uploadWeights(ctx, settings, weights); !s) {
        return s;
    }
    const std::uint64_t bytes = static_cast<std::uint64_t>(lattice.tiles) * kVoxels * static_cast<std::uint64_t>(stride) * sizeof(float);
    for (int i = 0; i < settings.iterations; ++i) {
        if (gpu::GpuStatus s = recordBlurOnce(ctx, lattice, weights, data, a, b, stride, background, bytes); !s) {
            return s;
        }
    }

    return {};
}

gpu::GpuStatus
sparseTileSharpenGpu(gpu::GpuRecordContext& ctx,
                     const SparseTileFieldGpu& device,
                     bool velocity,
                     const gpu::GpuBuffer& data,
                     int stride,
                     const float* background,
                     const SparseTileSharpenSettings& settings)
{
    if (const char* p = sharpenProblem(settings)) {
        return invalid(p);
    }
    if (const char* p = strideProblem(stride)) {
        return invalid(p);
    }
    const GpuLattice lattice = latticeOf(device, velocity);
    if ((lattice.tiles == 0) || (settings.blur.iterations == 0)) {
        return {};
    }
    GpuWeights weights;
    if (gpu::GpuStatus s = uploadWeights(ctx, settings.blur, weights); !s) {
        return s;
    }
    const std::uint64_t bytes = static_cast<std::uint64_t>(lattice.tiles) * kVoxels * static_cast<std::uint64_t>(stride) * sizeof(float);
    gpu::GpuBuffer* blurred = nullptr;
    gpu::GpuBuffer* a = nullptr;
    gpu::GpuBuffer* b = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(bytes, blurred); !s) {
        return s;
    }
    if (gpu::GpuStatus s = ctx.scratch(bytes, a); !s) {
        return s;
    }
    if (gpu::GpuStatus s = ctx.scratch(bytes, b); !s) {
        return s;
    }
    SparseFilterPush p = basePush(lattice, stride, background);
    const float threshold = static_cast<float>(settings.threshold);
    p.amount = static_cast<float>(settings.amount);
    p.threshold2 = threshold * threshold;
    const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.tiles) * kVoxels, &p.groupsX);
    for (int i = 0; i < settings.blur.iterations; ++i) {
        if (gpu::GpuStatus s = ctx.copyBuffer(data, 0, *blurred, 0, bytes); !s) {
            return s;
        }
        if (gpu::GpuStatus s = recordBlurOnce(ctx, lattice, weights, *blurred, *a, *b, stride, background, bytes); !s) {
            return s;
        }
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::sparse_filter_sharpen,
                                            { lattice.coords, lattice.neighbours, weights.buffer, blurred, &data }, p, threads);
            !s) {
            return s;
        }
        ctx.computeBarrier();
    }

    return {};
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
