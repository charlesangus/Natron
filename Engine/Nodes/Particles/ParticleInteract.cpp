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

#include "ParticleInteract.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include <QtCore/QString>
#include <QtCore/QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/Geo/GeoHashGrid.h"
#include "Engine/Geo/GeoPage.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/ParallelRenderArgs.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;

bool
isFinite(const Vec3& p)
{
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}

std::uint64_t
mix(std::uint64_t x)
{
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;

    return x ^ (x >> 31);
}

// Two particles at the same place have no direction between them: they part along a direction
// drawn from the pair, negated for the second, so the push stays equal and opposite.
Vec3
coincidentDirection(std::uint32_t self,
                    std::uint32_t other)
{
    const std::uint32_t lo = std::min(self, other);
    const std::uint32_t hi = std::max(self, other);
    std::uint64_t state = mix(((std::uint64_t)lo << 32) | hi);
    Vec3 u;

    for (std::size_t c = 0; c < 3; ++c) {
        state = mix(state);
        u[c] = 2. * (double)(state >> 11) / 9007199254740992. - 1.;
    }
    double len = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    if (!(len > 1e-6)) {
        u = { 1., 0., 0. };
        len = 1.;
    }
    const double sign = self == lo ? -1. : 1.;
    for (std::size_t c = 0; c < 3; ++c) {
        u[c] *= sign / len;
    }

    return u;
}

// The particles that interact, numbered in point order.
struct Participants {
    std::vector<Vec3> positions;
    // The pscale factor of each, 1 without pscale.
    std::vector<double> sizes;
    // The Scale Attribute value of each, 1 without one.
    std::vector<double> weights;
    // The participant number of each point offset, -1 for points that do not interact.
    std::vector<std::int64_t> byOffset;
    double largestSize = 0.;
};

// The candidates of one neighbour range are tested in blocks this long, then the hits summed.
constexpr std::size_t kCandidateBlock = 256;

// The gather asks whether to stop before every this many particles in grid order, so a crowded
// cell is interrupted within it, and sparse cells do not pay for a check each.
constexpr std::size_t kAbortCheckMask = 255;

/**
 * The interaction force on each participant into @p forces, three floats each. Each sums its
 * neighbours in double, in entries() order, alone, so the result does not depend on the number of
 * threads. False when @p aborted returned true, with @p forces incomplete.
 **/
bool
interactionForces(const GeoHashGrid& grid,
                  const Participants& part,
                  const ParticleInteractParams& params,
                  double reach,
                  bool attracts,
                  const ParticleInteract::AbortFunc& aborted,
                  std::vector<float>* forces)
{
    const std::vector<std::uint32_t>& entries = grid.entries();
    const std::vector<std::uint32_t>& starts = grid.cellStarts();
    const std::size_t count = entries.size();
    // The participants in grid order, so a cell's neighbours are read from contiguous memory.
    std::vector<double> x(count), y(count), z(count), size(count), weight(count);
    geoParallelFor((count + kGeoPageMask) >> kGeoPageBits, [&](std::size_t page) {
        const std::size_t begin = page << kGeoPageBits;
        const std::size_t end = std::min(count, begin + kGeoPageSize);
        for (std::size_t k = begin; k < end; ++k) {
            const std::size_t i = entries[k];
            x[k] = part.positions[i][0];
            y[k] = part.positions[i][1];
            z[k] = part.positions[i][2];
            size[k] = part.sizes[i];
            weight[k] = part.weights[i];
        } }, 2);

    forces->assign(3 * part.positions.size(), 0.f);
    std::atomic<bool> stopped { false };
    geoParallelFor(grid.cellCount(), [&](std::size_t cell) {
        if (stopped.load(std::memory_order_relaxed)) {
            return;
        }
        std::array<std::pair<std::size_t, std::size_t>, 27> ranges;
        std::size_t rangeCount = 0;
        grid.forEachRangeNearCell(cell, [&](std::size_t begin, std::size_t end) { ranges[rangeCount++] = std::make_pair(begin, end); });

        std::array<std::uint32_t, kCandidateBlock> hits;
        for (std::size_t a = starts[cell]; a < starts[cell + 1]; ++a) {
            if (aborted && ((a & kAbortCheckMask) == 0)) {
                if (stopped.load(std::memory_order_relaxed) || aborted()) {
                    stopped.store(true, std::memory_order_relaxed);

                    return;
                }
            }
            const double xi = x[a];
            const double yi = y[a];
            const double zi = z[a];
            const double si = size[a];
            const double wi = weight[a];
            double sum[3] = { 0., 0., 0. };
            for (std::size_t r = 0; r < rangeCount; ++r) {
                for (std::size_t block = ranges[r].first; block < ranges[r].second; block += kCandidateBlock) {
                    const std::size_t blockEnd = std::min(ranges[r].second, block + kCandidateBlock);
                    // Branch-free: most candidates fail, in no predictable pattern.
                    std::size_t hitCount = 0;
                    for (std::size_t b = block; b < blockEnd; ++b) {
                        const double dx = xi - x[b];
                        const double dy = yi - y[b];
                        const double dz = zi - z[b];
                        const double outer = reach * (0.5 * (si + size[b]));
                        hits[hitCount] = (std::uint32_t)b;
                        hitCount += (std::size_t)((dx * dx + dy * dy + dz * dz < outer * outer) & (b != a));
                    }
                    for (std::size_t h = 0; h < hitCount; ++h) {
                        const std::size_t b = hits[h];
                        const Vec3 d = { xi - x[b], yi - y[b], zi - z[b] };
                        const double s = 0.5 * (si + size[b]);
                        const double radius = params.radius * s;
                        const double outer = reach * s;
                        const double dist = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                        double magnitude;
                        if (dist < radius) {
                            magnitude = params.separation * (1. - dist / radius);
                        } else if (attracts && (outer > radius)) {
                            const double t = (dist - radius) / (outer - radius);
                            magnitude = -params.attraction * (1. - std::abs(2. * t - 1.));
                        } else {
                            continue;
                        }
                        magnitude *= 0.5 * (wi + weight[b]);
                        // Scaling d itself keeps the two forces of a pair exact negatives.
                        if (dist > 0.) {
                            const double along = magnitude / dist;
                            for (std::size_t c = 0; c < 3; ++c) {
                                sum[c] += along * d[c];
                            }
                        } else {
                            const Vec3 n = coincidentDirection(entries[a], entries[b]);
                            for (std::size_t c = 0; c < 3; ++c) {
                                sum[c] += magnitude * n[c];
                            }
                        }
                    }
                }
            }
            float* out = &(*forces)[3 * (std::size_t)entries[a]];
            for (std::size_t c = 0; c < 3; ++c) {
                out[c] = (float)sum[c];
            }
        } });

    return !stopped.load(std::memory_order_relaxed);
} // interactionForces
} // anonymous namespace

bool
ParticleInteract::apply(GeoDetailBuilder& builder,
                        const ParticleForceCommonParams& common,
                        const ParticleInteractParams& params,
                        ParticleForceResult* result,
                        std::string* error,
                        const AbortFunc& aborted)
{
    if (!common.enable) {
        return true;
    }
    if (!std::isfinite(params.radius) || !std::isfinite(params.attractionRadius)) {
        if (error) {
            *error = "Radius and Attraction Radius must be finite";
        }

        return false;
    }
    if (!ParticleForceCommon::preparePoints(builder, error)) {
        return false;
    }

    const GeoDetail& detail = builder.detail();
    GeoElementMask mask;
    std::vector<double> scales;
    if (!ParticleForceCommon::selectPoints(detail, common, &mask, &scales, error)) {
        return false;
    }
    const GeoAttribute* mass = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrMass);
    const GeoAttribute* pscale = params.usePscale ? detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrPscale) : NULL;
    std::vector<double> pscales;
    std::size_t pscaleStride = 1;
    if (pscale) {
        if (!GeoAttribOps::requireNumeric(*pscale, error)) {
            return false;
        }
        GeoAttribOps::readAll(*pscale, pscales);
        pscaleStride = (std::size_t)std::max(1, pscale->tupleSize());
    }

    const std::vector<Vec3> positions = geoPointPositions(detail);
    Participants part;
    part.byOffset.assign(positions.size(), -1);
    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        const std::size_t o = (std::size_t)offset;
        if (!mask[o] || (mass && !(mass->get<float>(o) > 0.f)) || !isFinite(positions[o])) {
            return;
        }
        const double size = pscale ? pscales[o * pscaleStride] : 1.;
        if (!(size >= 0.) || !std::isfinite(size)) {
            return;
        }
        part.byOffset[o] = (std::int64_t)part.positions.size();
        part.positions.push_back(positions[o]);
        part.sizes.push_back(size);
        part.weights.push_back(scales.empty() ? 1. : scales[o]);
        part.largestSize = std::max(part.largestSize, size);
    });

    const bool attracts = (params.attraction != 0.) && (params.attractionRadius > params.radius);
    const double reach = attracts ? params.attractionRadius : params.radius;
    const double cellSize = reach * part.largestSize;
    std::unique_ptr<const GeoHashGrid> grid;
    if ((part.positions.size() > 1) && (params.radius > 0.) && (cellSize > 0.)) {
        if (!std::isfinite(cellSize)) {
            if (error) {
                *error = "the interaction distance times the largest pscale is too large";
            }

            return false;
        }
        grid.reset(new GeoHashGrid(part.positions, cellSize));
    }

    std::vector<float> forces;
    if (grid && !interactionForces(*grid, part, params, reach, attracts, aborted, &forces)) {
        return false;
    }

    particleForceApplySelected(builder, eParticleForceWritesForce, mask, scales, [&](const ParticleForcePoint& point, float* force) {
        if (forces.empty()) {
            return;
        }
        const std::int64_t self = part.byOffset[(std::size_t)point.offset];
        if (self < 0) {
            return;
        }
        const float* add = &forces[3 * (std::size_t)self];
        for (int c = 0; c < 3; ++c) {
            force[c] += add[c];
        } }, result);

    return true;
} // ParticleInteract::apply

namespace {

void
setGpuError(std::string* error,
            const std::string& what)
{
    if (error) {
        *error = what;
    }
}

#ifdef NATRON_HAVE_GPU

// particleinteract.slang's InteractParams.
struct InteractGpuParams {
    std::uint32_t first = 0;
    std::uint32_t bound = 0;
    std::uint32_t stride = 0;
    std::uint32_t base = 0;
    std::uint32_t options = 0;
    std::uint32_t colP = 0;
    std::uint32_t colForce = 0;
    std::uint32_t colMass = 0;
    std::uint32_t colScale = 0;
    std::uint32_t colOrigin = 0;
    std::uint32_t colPscale = 0;
    std::uint32_t tokens = 0;
    std::uint32_t total = 0;
    std::uint32_t slotMask = 0;
    std::uint32_t count = 0;
    std::uint32_t sumsOffset = 0;
    std::uint32_t blocks = 0;
    std::uint32_t ctlIndex = 0;
    float radius = 0.f;
    float separation = 0.f;
    float attraction = 0.f;
    float reach = 0.f;
};
static_assert(sizeof(InteractGpuParams) == 88);

constexpr std::uint32_t kHasMass = 1u;
constexpr std::uint32_t kPscaleColumn = 16u;
constexpr std::uint32_t kPscaleInt = 32u;
constexpr std::uint32_t kPscaleStatic = 64u;
constexpr std::uint32_t kAttracts = 128u;

constexpr std::uint32_t kCtlParticipants = 1u;
constexpr std::uint32_t kCtlBinned = 2u;
constexpr std::uint32_t kCtlWords = 4u;

constexpr std::size_t kScanBlock = 256u;
constexpr std::size_t kUpdateBytes = 65536u;
// The most threads one dispatch of a 64- or 256-wide kernel reaches with 65535 workgroups.
constexpr std::size_t kBand = 65535u * 64u;
constexpr std::size_t kScanBand = 65535u * kScanBlock;
// Small enough that a dense cluster's gather splits into submits an abort can fall between.
constexpr std::size_t kGatherBand = 16384u;
// The charge per particle gathered: its 27 cells and a few neighbours in each.
constexpr std::uint64_t kGatherWork = 64u;

std::uint32_t
floatBits(float value)
{
    std::uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));

    return bits;
}

gpu::GpuStatus
uploadWords(gpu::GpuRecordContext& context,
            std::span<const std::uint32_t> words,
            gpu::GpuBuffer*& out)
{
    const std::size_t bytes = std::max<std::size_t>(words.size_bytes(), 16u);
    gpu::GpuStatus st = context.scratch(VkDeviceSize(bytes), out);
    if (!st || !out) {
        return st;
    }
    const std::span<const std::byte> all = std::as_bytes(words);
    for (std::size_t at = 0; st && at < all.size(); at += kUpdateBytes) {
        st = context.updateBuffer(*out, VkDeviceSize(at), all.subspan(at, std::min(kUpdateBytes, all.size() - at)));
    }

    return st;
}

// The largest power of two not above n, for n of 1 or more.
std::uint64_t
powerOfTwoBelow(std::uint64_t n)
{
    std::uint64_t p = 1;
    while (p <= n / 2) {
        p <<= 1;
    }

    return p;
}

// Records the dispatches of one kernel over count threads in bands, with the band's first
// thread in params.first.
gpu::GpuStatus
dispatchBands(gpu::GpuRecordContext& context,
              gpu::GpuKernelId kernel,
              std::span<const gpu::GpuBuffer* const> buffers,
              InteractGpuParams params,
              std::size_t count,
              std::size_t band)
{
    gpu::GpuStatus st;
    for (std::size_t first = 0; st && first < count; first += band) {
        params.first = (std::uint32_t)first;
        const std::uint32_t threads = (std::uint32_t)std::min(band, count - first);
        st = context.dispatch(kernel, buffers, std::as_bytes(std::span(&params, 1)), { threads, 1u, 1u });
    }

    return st;
}

// The exclusive prefix sums of count values that kernel scans, each relative to its block of
// kScanBlock, with the blocks' starts in the control buffer at sumsOffset and the total in its
// word ctlIndex.
gpu::GpuStatus
recordScan(gpu::GpuRecordContext& context,
           gpu::GpuKernelId kernel,
           std::span<const gpu::GpuBuffer* const> buffers,
           InteractGpuParams params,
           std::uint32_t count,
           std::uint32_t sumsOffset,
           std::uint32_t ctlIndex)
{
    params.count = count;
    params.sumsOffset = sumsOffset;
    params.blocks = (std::uint32_t)((count + kScanBlock - 1) / kScanBlock);
    params.ctlIndex = ctlIndex;
    gpu::GpuStatus st = dispatchBands(context, kernel, buffers, params, count, kScanBand);
    if (st) {
        context.computeBarrier();
        params.first = 0;
        st = context.dispatch(gpu::GpuKernelId::particleinteract_scan_sums, buffers, std::as_bytes(std::span(&params, 1)), { (std::uint32_t)kScanBlock, 1u, 1u });
    }
    if (st) {
        context.computeBarrier();
    }

    return st;
}

#endif // NATRON_HAVE_GPU

} // anonymous namespace

#ifndef NATRON_HAVE_GPU

ParticleGpuStatusEnum
ParticleInteract::recordGpu(ParticleGpuState&,
                            gpu::GpuRecordContext&,
                            const ParticleForceCommonParams&,
                            const ParticleInteractParams&,
                            std::string* error)
{
    setGpuError(error, "built without the GPU backend");

    return eParticleGpuFailed;
}

#else // NATRON_HAVE_GPU

ParticleGpuStatusEnum
ParticleInteract::recordGpu(ParticleGpuState& state,
                            gpu::GpuRecordContext& context,
                            const ParticleForceCommonParams& common,
                            const ParticleInteractParams& params,
                            std::string* error)
{
    if (!common.enable) {
        return eParticleGpuDone;
    }
    if (!std::isfinite(params.radius) || !std::isfinite(params.attractionRadius)) {
        setGpuError(error, "Radius and Attraction Radius must be finite");

        return eParticleGpuFailed;
    }
    const int colP = state.column(GeoDetail::kPositionName);
    const int colForce = state.column(kGeoParticleAttrForce);
    const int colMass = state.column(kGeoParticleAttrMass);
    if (colP < 0 || colForce < 0 || state.originColumn() < 0) {
        setGpuError(error, "the particles on the GPU lack P or force");

        return eParticleGpuFailed;
    }

    ParticleGpuSelection selection;
    selection.group = common.group;
    ParticleGpuSelectionBuffers selected;
    const ParticleGpuStatusEnum selectedStatus = ParticleGpu::recordSelection(state, context, selection, common.scaleAttribute, &selected, error);
    if (selectedStatus != eParticleGpuDone) {
        return selectedStatus;
    }

    const GeoDetail& source = state.source();
    const GeoAttribute* pscale = params.usePscale ? source.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrPscale) : NULL;
    if (pscale && !GeoAttribOps::requireNumeric(*pscale, error)) {
        return eParticleGpuFailed;
    }
    const std::size_t total = state.liveBound();
    if (!(params.radius > 0.) || total < 2 || state.chunkCount() == 0) {
        context.computeBarrier();

        return eParticleGpuDone;
    }

    InteractGpuParams p;
    const bool attracts = (params.attraction != 0.) && (params.attractionRadius > params.radius);
    p.options = (colMass >= 0 ? kHasMass : 0u) | selected.scaleOptions | (attracts ? kAttracts : 0u);
    p.colP = (std::uint32_t)colP;
    p.colForce = (std::uint32_t)colForce;
    p.colMass = (std::uint32_t)std::max(colMass, 0);
    p.colScale = selected.colScale;
    p.colOrigin = (std::uint32_t)state.originColumn();
    p.tokens = selected.tokens;
    p.radius = (float)params.radius;
    p.separation = (float)params.separation;
    p.attraction = (float)params.attraction;
    p.reach = (float)(attracts ? params.attractionRadius : params.radius);

    std::vector<std::uint32_t> sizeWords;
    if (pscale) {
        const int column = state.column(kGeoParticleAttrPscale, 0);
        if (column >= 0) {
            p.colPscale = (std::uint32_t)column;
            p.options |= kPscaleColumn | (state.columns()[(std::size_t)column].storage == eGeoStorageInt32 ? kPscaleInt : 0u);
        } else {
            std::vector<double> values;
            GeoAttribOps::readAll(*pscale, values);
            const std::size_t stride = (std::size_t)std::max(1, pscale->tupleSize());
            sizeWords.resize(values.size() / stride);
            for (std::size_t i = 0; i < sizeWords.size(); ++i) {
                sizeWords[i] = floatBits((float)values[i * stride]);
            }
            p.options |= kPscaleStatic;
        }
    }

    const std::uint64_t slots = std::max<std::uint64_t>(powerOfTwoBelow(total), kScanBlock);
    const std::uint64_t elementBlocksOffset = kCtlWords + slots / kScanBlock;
    const std::uint64_t controlWords = elementBlocksOffset + (total + kScanBlock - 1) / kScanBlock;
    const std::uint64_t limit = context.maxScratchBytes();
    if (controlWords * 4u > limit || std::uint64_t(total) * 4u > limit || slots * 4u > limit || sizeWords.size() * 4u > limit) {
        setGpuError(error, "the GPU's storage buffers are too small for the particles' interaction grid");

        return eParticleGpuFailed;
    }
    p.total = (std::uint32_t)total;
    p.slotMask = (std::uint32_t)(slots - 1u);

    // staticSizes, then partX to sorted and flags and ranks of total words, slotCounts and
    // slotStarts of slots words, and control, as particleinteract.slang binds them from 4.
    enum {
        eStaticSizes = 0,
        ePartX,
        ePartY,
        ePartZ,
        ePartSize,
        ePartWeight,
        eKeyLow,
        eKeyHigh,
        eBinned,
        eSorted,
        eSlotCounts,
        eFlags,
        eSlotStarts,
        eRanks,
        eControl,
        eScratchCount,
    };
    std::array<gpu::GpuBuffer*, eScratchCount> scratch {};
    gpu::GpuStatus st = uploadWords(context, sizeWords, scratch[eStaticSizes]);
    for (int b = ePartX; st && scratch[(std::size_t)b - 1] && b < eScratchCount; ++b) {
        const std::uint64_t words = (b == eSlotCounts || b == eSlotStarts) ? slots : (b == eControl ? controlWords : std::uint64_t(total));
        st = context.scratch(VkDeviceSize(words * 4u), scratch[(std::size_t)b]);
    }
    if (!st || !scratch[eScratchCount - 1]) {
        setGpuError(error, std::string("the GPU has no room for the particles' interaction grid") + (st.message.empty() ? std::string() : ": " + st.message));

        return st.aborted ? eParticleGpuAborted : eParticleGpuFailed;
    }
    st = context.fillBuffer(*scratch[eSlotCounts], VkDeviceSize(slots * 4u), 0u);
    if (st) {
        st = context.fillBuffer(*scratch[eControl], VkDeviceSize(kCtlWords * 4u), 0u);
    }

    std::vector<std::size_t> bases(state.chunkCount());
    for (std::size_t i = 1; i < bases.size(); ++i) {
        bases[i] = bases[i - 1] + state.chunk(i - 1).bound;
    }
    typedef std::array<const gpu::GpuBuffer*, 5 + eScratchCount - 1> Buffers;
    const auto buffersOf = [&](const ParticleGpuChunk& chunk) {
        Buffers buffers {};
        buffers[0] = chunk.data;
        buffers[1] = chunk.meta;
        buffers[2] = selected.program;
        buffers[3] = selected.staticScales;
        std::copy(scratch.begin(), scratch.end(), buffers.begin() + 4);

        return buffers;
    };
    const auto chunkParams = [&](std::size_t i) {
        const ParticleGpuChunk chunk = state.chunk(i);
        InteractGpuParams cp = p;
        cp.bound = chunk.bound;
        cp.stride = chunk.capacity;
        cp.base = (std::uint32_t)bases[i];

        return cp;
    };
    const auto overChunks = [&](gpu::GpuKernelId kernel) {
        gpu::GpuStatus status;
        for (std::size_t i = 0; status && i < state.chunkCount(); ++i) {
            const Buffers buffers = buffersOf(state.chunk(i));
            status = dispatchBands(context, kernel, std::span<const gpu::GpuBuffer* const>(buffers), chunkParams(i), state.chunk(i).bound, kBand);
        }
        if (status) {
            context.computeBarrier();
        }

        return status;
    };
    // The kernels over every chunk's participants at once bind the first chunk, which they do not read.
    InteractGpuParams global = chunkParams(0);
    global.count = (std::uint32_t)total;
    const Buffers globalBuffers = buffersOf(state.chunk(0));
    const std::span<const gpu::GpuBuffer* const> globalSpan(globalBuffers);

    if (st) {
        st = overChunks(gpu::GpuKernelId::particleinteract_classify);
    }
    if (st) {
        st = recordScan(context, gpu::GpuKernelId::particleinteract_scan_flags, globalSpan, global, (std::uint32_t)total, (std::uint32_t)elementBlocksOffset, kCtlParticipants);
    }
    if (st) {
        st = overChunks(gpu::GpuKernelId::particleinteract_place);
    }
    if (st) {
        st = recordScan(context, gpu::GpuKernelId::particleinteract_scan_slots, globalSpan, global, (std::uint32_t)slots, kCtlWords, kCtlBinned);
    }
    if (st) {
        st = dispatchBands(context, gpu::GpuKernelId::particleinteract_bin, globalSpan, global, total, kBand);
    }
    if (st) {
        context.computeBarrier();
        st = dispatchBands(context, gpu::GpuKernelId::particleinteract_sort, globalSpan, global, total, kBand);
    }
    if (st) {
        context.computeBarrier();
        st = context.chargeWork(std::uint64_t(total) * (16u + selected.tokens));
    }
    for (std::size_t i = 0; st && i < state.chunkCount(); ++i) {
        const Buffers buffers = buffersOf(state.chunk(i));
        InteractGpuParams cp = chunkParams(i);
        for (std::size_t at = 0; st && at < cp.bound; at += kGatherBand) {
            cp.first = (std::uint32_t)at;
            const std::uint32_t threads = (std::uint32_t)std::min<std::size_t>(kGatherBand, cp.bound - at);
            st = context.dispatch(gpu::GpuKernelId::particleinteract_gather, std::span<const gpu::GpuBuffer* const>(buffers), std::as_bytes(std::span(&cp, 1)), { threads, 1u, 1u });
            if (st) {
                context.computeBarrier();
                st = context.chargeWork(std::uint64_t(threads) * kGatherWork);
            }
        }
    }
    if (!st) {
        setGpuError(error, std::string("the GPU particle interaction could not be recorded") + (st.message.empty() ? std::string() : ": " + st.message));

        return st.aborted ? eParticleGpuAborted : eParticleGpuFailed;
    }

    return eParticleGpuDone;
} // ParticleInteract::recordGpu

#endif // NATRON_HAVE_GPU

bool
ParticleInteract::gpuFormRuns(double time,
                              ViewSpec view,
                              std::string* reason) const
{
    return commonGpuFormRuns(time, view, reason);
}

ParticleGpuStatusEnum
ParticleInteract::recordGpuForm(ParticleGpuState& state,
                                gpu::GpuRecordContext& context,
                                double time,
                                ViewSpec view,
                                bool /*byPassCache*/,
                                std::string* error) const
{
    return recordGpu(state, context, readCommonParams(time, view), readParams(time, view), error);
}

ParticleInteract::ParticleInteract(NodePtr node)
    : ParticleForceNode(node)
{
}

ParticleInteract::~ParticleInteract()
{
}

const NodeSpec*
ParticleInteract::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
ParticleInteract::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the interaction"));

    const ParticleInteractParams defaults;
    _radius = geoOpsAddDoubleKnob(this, page, tr("Radius"), kParticleInteractParamRadius,
                                  tr("Two particles closer than this push each other apart. With Use Pscale on, it is "
                                     "multiplied by the mean pscale of the two, so 2 is where two particles touch. "
                                     "0 turns the interaction off."),
                                  1, defaults.radius, 0., 10.);
    _separation = geoOpsAddDoubleKnob(this, page, tr("Separation"), kParticleInteractParamSeparation,
                                      tr("The push between two particles at the same place. It falls linearly to 0 as "
                                         "they reach Radius apart. Values large against mass / substep length make the "
                                         "particles jitter: add substeps on ParticleSolverEnd."),
                                      1, defaults.separation, 0., 100.);
    _attraction = geoOpsAddDoubleKnob(this, page, tr("Attraction"), kParticleInteractParamAttraction,
                                      tr("The strongest pull between two particles between Radius and Attraction Radius "
                                         "apart, reached halfway across that band. 0 leaves only the push; a negative "
                                         "value pushes in the band instead."),
                                      1, defaults.attraction, 0., 100.);
    _attractionRadius = geoOpsAddDoubleKnob(this, page, tr("Attraction Radius"), kParticleInteractParamAttractionRadius,
                                            tr("The outer edge of the attraction band, scaled by pscale as Radius is. At "
                                               "or below Radius there is no band."),
                                            1, defaults.attractionRadius, 0., 10.);
    _usePscale = geoOpsAddBoolKnob(this, page, tr("Use Pscale"), kParticleInteractParamUsePscale,
                                   tr("Multiplies Radius and Attraction Radius by the mean pscale of each pair, so larger "
                                      "particles keep farther apart. Particles without pscale count as 1."),
                                   defaults.usePscale);
}

ParticleInteractParams
ParticleInteract::readParams(double time,
                             ViewSpec view) const
{
    using GeoAttribOps::valueAt;

    ParticleInteractParams p;
    p.radius = valueAt<KnobDouble, double>(_radius, p.radius, time, view);
    p.separation = valueAt<KnobDouble, double>(_separation, p.separation, time, view);
    p.attraction = valueAt<KnobDouble, double>(_attraction, p.attraction, time, view);
    p.attractionRadius = valueAt<KnobDouble, double>(_attractionRadius, p.attractionRadius, time, view);
    p.usePscale = valueAt<KnobBool, bool>(_usePscale, p.usePscale, time, view);

    return p;
}

StatusEnum
ParticleInteract::renderGeometry(const GeoRenderActionArgs& args,
                                 GeoDetailConstPtr* outputDetail,
                                 std::string* errorMessage)
{
    const ParticleForceCommonParams common = readCommonParams(args.time, args.view);
    const ParticleInteractParams p = readParams(args.time, args.view);

    // The gather runs on pool threads, where this node's abort state is not visible: they read the
    // render's abort info, and the stop latched by the render thread, which can ask aborted().
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    const AbortableRenderInfoPtr render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    const QThread* const renderThread = QThread::currentThread();
    std::atomic<bool> stopped { false };
    const AbortFunc isAborted = [this, render, renderThread, &stopped]() {
        if (stopped.load(std::memory_order_relaxed)) {
            return true;
        }
        const bool stop = (render && render->isAborted()) || (QThread::currentThread() == renderThread && aborted());
        if (stop) {
            stopped.store(true, std::memory_order_relaxed);
        }

        return stop;
    };

    return renderForce(args, [&](GeoDetailBuilder& builder, ParticleForceResult* result, std::string* error) { return apply(builder, common, p, result, error, isAborted); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
