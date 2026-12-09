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

#include "ParticleAttract.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QtCore/QString>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/Geo/GeoPointTree.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Particles/ParticleEmit.h"
#include "Engine/ParallelRenderArgs.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;

// The id attribute's first component per offset, or empty when there is none. Ids are whole
// numbers; a fractional one is rounded to the nearest.
bool
readIds(const GeoDetail& detail,
        std::vector<std::int64_t>* ids,
        std::string* error)
{
    ids->clear();
    const GeoAttribute* id = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrId);
    if (!id) {
        return true;
    }
    if (!GeoAttribOps::requireNumeric(*id, error)) {
        return false;
    }
    std::vector<double> values;
    GeoAttribOps::readAll(*id, values);
    const std::size_t stride = (std::size_t)id->tupleSize();
    ids->resize(stride > 0 ? values.size() / stride : 0);
    for (std::size_t i = 0; i < ids->size(); ++i) {
        const double v = values[i * stride];
        (*ids)[i] = std::isfinite(v) ? (std::int64_t)std::llround(v) : -1;
    }

    return true;
}
} // anonymous namespace

bool
ParticleAttract::apply(GeoDetailBuilder& builder,
                       const ParticleForceCommonParams& common,
                       const ParticleAttractParams& params,
                       const GeoDetail* targets,
                       ParticleForceResult* result,
                       std::string* error)
{
    if (!common.enable) {
        return true;
    }

    const auto spring = [&params](const ParticleForcePoint& point, const Vec3& target, float* force) {
        for (int c = 0; c < 3; ++c) {
            const std::size_t k = (std::size_t)c;
            force[c] += (float)(point.scale * (params.strength * (target[k] - point.position[k]) - params.damping * (double)point.velocity[c]));
        }
    };

    if (params.mode == eParticleAttractModeGoal) {
        return particleForceApply(builder, common, eParticleForceWritesForce, [&](const ParticleForcePoint& point, float* force) { spring(point, params.goal, force); }, result, error);
    }

    if (!targets || (targets->pointCount() == 0)) {
        if (result) {
            result->info = "ParticleAttract has no target points, so it leaves the particles alone. Connect points to Targets, or use the Goal mode.";
        }

        return true;
    }

    const std::vector<Vec3> targetPositions = geoPointPositions(*targets);
    const GeoIndexMap& targetMap = targets->pointMap();

    if (params.match == eParticleAttractMatchNearest) {
        const std::shared_ptr<const GeoPointTree> tree = GeoPointTree::forDetail(*targets);
        if (!tree) {
            return true;
        }

        return particleForceApply(builder, common, eParticleForceWritesForce, [&](const ParticleForcePoint& point, float* force) {
            const GeoIndex nearest = tree->nearest(point.position);
            if (nearest < 0) {
                return;
            }
            spring(point, targetPositions[(std::size_t)targetMap.offsetFromIndex(nearest)], force); }, result, error);
    }

    // By id: a target without ids is numbered by point, as particles without ids are, and the
    // first target with an id wins over later ones.
    std::vector<std::int64_t> targetIds;
    if (!readIds(*targets, &targetIds, error)) {
        return false;
    }
    std::unordered_map<std::int64_t, GeoOffset> byId;
    byId.reserve((std::size_t)targets->pointCount());
    targetMap.forEachLive([&](GeoIndex index, GeoOffset offset) {
        const std::int64_t id = targetIds.empty() ? (std::int64_t)index : targetIds[(std::size_t)offset];
        byId.emplace(id, offset);
    });
    std::vector<std::int64_t> particleIds;
    if (!readIds(builder.detail(), &particleIds, error)) {
        return false;
    }

    return particleForceApply(builder, common, eParticleForceWritesForce, [&](const ParticleForcePoint& point, float* force) {
        const std::int64_t id = particleIds.empty() ? (std::int64_t)point.index : particleIds[(std::size_t)point.offset];
        const auto found = byId.find(id);
        if (found == byId.end()) {
            return;
        }
        spring(point, targetPositions[(std::size_t)found->second], force); }, result, error);
} // ParticleAttract::apply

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

// particleattract.slang's AttractParams.
struct AttractGpuParams {
    std::uint32_t first = 0;
    std::uint32_t bound = 0;
    std::uint32_t stride = 0;
    std::uint32_t options = 0;
    std::uint32_t colP = 0;
    std::uint32_t colV = 0;
    std::uint32_t colForce = 0;
    std::uint32_t colMass = 0;
    std::uint32_t colScale = 0;
    std::uint32_t colOrigin = 0;
    std::uint32_t colId = 0;
    std::uint32_t tokens = 0;
    std::uint32_t mode = 0;
    std::uint32_t targetCount = 0;
    std::uint32_t binnedCount = 0;
    std::uint32_t lookupCount = 0;
    std::uint32_t nx = 1;
    std::uint32_t ny = 1;
    std::uint32_t nz = 1;
    std::uint32_t pad = 0;
    float origin[4] = { 0.f, 0.f, 0.f, 0.f };
    float cellsPerUnit[4] = { 0.f, 0.f, 0.f, 0.f };
    std::uint32_t spring[4] = { 0u, 0u, 0u, 0u };
};
static_assert(sizeof(AttractGpuParams) == 128);

constexpr std::uint32_t kHasMass = 1u;

// particleattract.slang's kMode*.
enum {
    eAttractModeGoal = 0,
    eAttractModeId = 1,
    eAttractModeNearest = 2,
};

constexpr std::size_t kUpdateBytes = 65536u;
// The most threads one dispatch of a 64-wide kernel reaches with 65535 workgroups.
constexpr std::size_t kBand = 65535u * 64u;
// The charge per particle: a spring, and for Nearest a search of a few cells.
constexpr std::uint64_t kSpringWork = 8u;
constexpr std::uint64_t kNearestWork = 64u;

// particleattract.slang's kTargetWords.
constexpr std::size_t kTargetWords = 10;
// Up to this many binned targets share one cell; past it the grid aims for kTargetsPerCell each.
constexpr std::size_t kOneCellTargets = 32;
constexpr double kTargetsPerCell = 2.;
constexpr double kCellsPerAxis = 1024.;
// An axis whose extent is below this fraction of the largest is not divided.
constexpr double kFlatAxis = 1e-6;

struct AttractTarget {
    std::uint32_t index = 0;
    std::int64_t id = 0;
    std::array<double, 3> p {};
};

// particleattract.slang's target tables.
struct AttractTables {
    std::vector<std::uint32_t> targets;
    std::vector<std::uint32_t> cellStarts;
    std::vector<float> edges;
    std::vector<std::uint32_t> lookup;
    std::uint32_t count = 0;
    std::uint32_t binned = 0;
    std::array<std::uint32_t, 3> cells = { 1u, 1u, 1u };
    std::array<float, 3> origin = { 0.f, 0.f, 0.f };
    std::array<float, 3> cellsPerUnit = { 0.f, 0.f, 0.f };
};

void
appendTarget(AttractTables* tables,
             const AttractTarget& target)
{
    std::uint32_t words[kTargetWords];
    words[0] = target.index;
    for (std::size_t c = 0; c < 3; ++c) {
        std::uint64_t bits;
        std::memcpy(&bits, &target.p[c], sizeof(bits));
        words[1 + 2 * c] = (std::uint32_t)bits;
        words[2 + 2 * c] = (std::uint32_t)(bits >> 32);
        const float f = (float)target.p[c];
        std::memcpy(&words[7 + c], &f, sizeof(f));
    }
    tables->targets.insert(tables->targets.end(), words, words + kTargetWords);
    ++tables->count;
}

// particleattract.slang's queryCell().
std::uint32_t
cellOf(float v,
       float origin,
       float cellsPerUnit,
       std::uint32_t n)
{
    const float x = std::floor((v - origin) * cellsPerUnit);
    if ((n <= 1u) || !(x > 0.f)) {
        return 0u;
    }

    return x >= (float)(n - 1u) ? n - 1u : (std::uint32_t)x;
}

// The targets without a NaN coordinate, whose distance is never NaN for a finite particle, binned
// in a grid of about kTargetsPerCell a cell, then those beyond the float range unbinned.
void
buildNearestTables(std::span<const AttractTarget> all,
                   AttractTables* tables)
{
    std::vector<AttractTarget> binned;
    std::vector<AttractTarget> beyond;
    std::vector<std::array<float, 3>> floats;
    for (const AttractTarget& t : all) {
        if (std::isnan(t.p[0]) || std::isnan(t.p[1]) || std::isnan(t.p[2])) {
            continue;
        }
        const std::array<float, 3> f = { (float)t.p[0], (float)t.p[1], (float)t.p[2] };
        if (std::isfinite(f[0]) && std::isfinite(f[1]) && std::isfinite(f[2])) {
            binned.push_back(t);
            floats.push_back(f);
        } else {
            beyond.push_back(t);
        }
    }

    std::array<float, 3> lo = { 0.f, 0.f, 0.f };
    std::array<float, 3> hi = { 0.f, 0.f, 0.f };
    for (std::size_t i = 0; i < floats.size(); ++i) {
        for (std::size_t c = 0; c < 3; ++c) {
            lo[c] = i == 0 ? floats[i][c] : std::min(lo[c], floats[i][c]);
            hi[c] = i == 0 ? floats[i][c] : std::max(hi[c], floats[i][c]);
        }
    }
    std::array<double, 3> extent;
    double largest = 0.;
    for (std::size_t c = 0; c < 3; ++c) {
        extent[c] = (double)hi[c] - (double)lo[c];
        largest = std::max(largest, extent[c]);
    }
    std::array<bool, 3> divided = { false, false, false };
    if ((binned.size() > kOneCellTargets) && (largest > 0.)) {
        for (std::size_t c = 0; c < 3; ++c) {
            divided[c] = extent[c] > kFlatAxis * largest;
        }
    }
    const double wanted = (double)binned.size() / kTargetsPerCell;
    // An axis too short for two cells at the side the others give is dropped and the side
    // recomputed, so the cell count stays near wanted.
    for (int pass = 0; pass < 3; ++pass) {
        double volume = 1.;
        int axes = 0;
        for (std::size_t c = 0; c < 3; ++c) {
            if (divided[c]) {
                volume *= extent[c];
                ++axes;
            }
        }
        tables->cells = { 1u, 1u, 1u };
        if (axes == 0) {
            break;
        }
        const double side = std::pow(volume / wanted, 1. / axes);
        if (!std::isfinite(side) || !(side > 0.)) {
            break;
        }
        bool dropped = false;
        for (std::size_t c = 0; c < 3; ++c) {
            if (!divided[c]) {
                continue;
            }
            const double n = std::floor(extent[c] / side) + 1.;
            if (n < 2.) {
                divided[c] = false;
                dropped = true;
            }
            tables->cells[c] = (std::uint32_t)std::clamp(n, 1., kCellsPerAxis);
        }
        if (!dropped) {
            break;
        }
    }
    for (std::size_t c = 0; c < 3; ++c) {
        tables->origin[c] = lo[c];
        tables->cellsPerUnit[c] = tables->cells[c] > 1u ? (float)((double)tables->cells[c] / extent[c]) : 0.f;
    }

    const std::size_t cellCount = (std::size_t)tables->cells[0] * tables->cells[1] * tables->cells[2];
    std::vector<std::uint32_t> cellOfTarget(binned.size());
    tables->cellStarts.assign(cellCount + 1, 0u);
    const float inf = std::numeric_limits<float>::infinity();
    std::array<std::vector<float>, 3> slabLow;
    std::array<std::vector<float>, 3> slabHigh;
    for (std::size_t c = 0; c < 3; ++c) {
        slabLow[c].assign(tables->cells[c], inf);
        slabHigh[c].assign(tables->cells[c], -inf);
    }
    for (std::size_t i = 0; i < binned.size(); ++i) {
        std::array<std::uint32_t, 3> at;
        for (std::size_t c = 0; c < 3; ++c) {
            at[c] = cellOf(floats[i][c], tables->origin[c], tables->cellsPerUnit[c], tables->cells[c]);
            slabLow[c][at[c]] = std::min(slabLow[c][at[c]], floats[i][c]);
            slabHigh[c][at[c]] = std::max(slabHigh[c][at[c]], floats[i][c]);
        }
        cellOfTarget[i] = (at[2] * tables->cells[1] + at[1]) * tables->cells[0] + at[0];
        ++tables->cellStarts[cellOfTarget[i] + 1];
    }
    for (std::size_t k = 0; k < cellCount; ++k) {
        tables->cellStarts[k + 1] += tables->cellStarts[k];
    }
    std::vector<std::size_t> order(binned.size());
    std::vector<std::uint32_t> next(tables->cellStarts.begin(), tables->cellStarts.end() - 1);
    for (std::size_t i = 0; i < binned.size(); ++i) {
        order[next[cellOfTarget[i]]++] = i;
    }
    for (const std::size_t i : order) {
        appendTarget(tables, binned[i]);
    }
    tables->binned = tables->count;
    for (const AttractTarget& t : beyond) {
        appendTarget(tables, t);
    }

    tables->edges.clear();
    for (std::size_t c = 0; c < 3; ++c) {
        std::vector<float> low = slabLow[c];
        for (std::size_t k = low.size(); k-- > 1;) {
            low[k - 1] = std::min(low[k - 1], low[k]);
        }
        tables->edges.insert(tables->edges.end(), low.begin(), low.end());
    }
    for (std::size_t c = 0; c < 3; ++c) {
        std::vector<float> high = slabHigh[c];
        for (std::size_t k = 1; k < high.size(); ++k) {
            high[k] = std::max(high[k], high[k - 1]);
        }
        tables->edges.insert(tables->edges.end(), high.begin(), high.end());
    }
}

// Every live target in point order, and its first id's slot sorted by id. The particles' ids
// are int32 on the device, so a target id outside that range matches none.
void
buildIdTables(std::span<const AttractTarget> all,
              AttractTables* tables)
{
    std::unordered_map<std::int64_t, std::uint32_t> byId;
    byId.reserve(all.size());
    for (const AttractTarget& t : all) {
        byId.emplace(t.id, tables->count);
        appendTarget(tables, t);
    }
    std::vector<std::pair<std::int32_t, std::uint32_t>> pairs;
    pairs.reserve(byId.size());
    for (const auto& [id, slot] : byId) {
        if ((id >= std::numeric_limits<std::int32_t>::min()) && (id <= std::numeric_limits<std::int32_t>::max())) {
            pairs.emplace_back((std::int32_t)id, slot);
        }
    }
    std::sort(pairs.begin(), pairs.end());
    for (const auto& [id, slot] : pairs) {
        std::uint32_t bits;
        std::memcpy(&bits, &id, sizeof(bits));
        tables->lookup.push_back(bits);
        tables->lookup.push_back(slot);
    }
}

template <typename T>
gpu::GpuStatus
uploadWords(gpu::GpuRecordContext& context,
            std::span<const T> words,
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

#endif // NATRON_HAVE_GPU

} // anonymous namespace

#ifndef NATRON_HAVE_GPU

ParticleGpuStatusEnum
ParticleAttract::recordGpu(ParticleGpuState&,
                           gpu::GpuRecordContext&,
                           const ParticleForceCommonParams&,
                           const ParticleAttractParams&,
                           const GeoDetail*,
                           std::string* error)
{
    setGpuError(error, "built without the GPU backend");

    return eParticleGpuFailed;
}

#else // NATRON_HAVE_GPU

ParticleGpuStatusEnum
ParticleAttract::recordGpu(ParticleGpuState& state,
                           gpu::GpuRecordContext& context,
                           const ParticleForceCommonParams& common,
                           const ParticleAttractParams& params,
                           const GeoDetail* targets,
                           std::string* error)
{
    if (!common.enable) {
        return eParticleGpuDone;
    }
    const bool goal = params.mode == eParticleAttractModeGoal;
    if (!goal && (!targets || (targets->pointCount() == 0))) {
        return eParticleGpuDone;
    }
    const int colP = state.column(GeoDetail::kPositionName);
    const int colV = state.column(kGeoParticleAttrVelocity);
    const int colForce = state.column(kGeoParticleAttrForce);
    const int colMass = state.column(kGeoParticleAttrMass);
    const int colId = state.column(kGeoParticleAttrId);
    if (colP < 0 || colV < 0 || colForce < 0 || state.originColumn() < 0) {
        setGpuError(error, "the particles on the GPU lack P, v or force");

        return eParticleGpuFailed;
    }

    AttractGpuParams p;
    AttractTables tables;
    if (goal) {
        p.mode = eAttractModeGoal;
        AttractTarget target;
        target.p = params.goal;
        appendTarget(&tables, target);
    } else {
        std::vector<std::int64_t> ids;
        if (params.match == eParticleAttractMatchId) {
            if (colId < 0) {
                setGpuError(error, "the particles on the GPU lack id");

                return eParticleGpuFailed;
            }
            if (!readIds(*targets, &ids, error)) {
                return eParticleGpuFailed;
            }
        }
        const std::vector<Vec3> positions = geoPointPositions(*targets);
        std::vector<AttractTarget> all;
        all.reserve((std::size_t)targets->pointCount());
        targets->pointMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
            AttractTarget target;
            target.index = (std::uint32_t)index;
            target.id = ids.empty() ? (std::int64_t)index : ids[(std::size_t)offset];
            target.p = positions[(std::size_t)offset];
            all.push_back(target);
        });
        if (params.match == eParticleAttractMatchId) {
            p.mode = eAttractModeId;
            buildIdTables(all, &tables);
        } else {
            p.mode = eAttractModeNearest;
            buildNearestTables(all, &tables);
        }
    }
    if (tables.cellStarts.empty()) {
        tables.cellStarts.assign(2, 0u);
    }
    if (tables.edges.empty()) {
        tables.edges.assign(6, 0.f);
    }

    const std::uint64_t limit = context.maxScratchBytes();
    if (tables.targets.size() * 4u > limit || tables.cellStarts.size() * 4u > limit || tables.edges.size() * 4u > limit || tables.lookup.size() * 4u > limit) {
        setGpuError(error, "the GPU's storage buffers are too small for the attraction's targets");

        return eParticleGpuFailed;
    }

    ParticleGpuSelection selection;
    selection.group = common.group;
    ParticleGpuSelectionBuffers selected;
    const ParticleGpuStatusEnum selectedStatus = ParticleGpu::recordSelection(state, context, selection, common.scaleAttribute, &selected, error);
    if (selectedStatus != eParticleGpuDone) {
        return selectedStatus;
    }

    p.options = (colMass >= 0 ? kHasMass : 0u) | selected.scaleOptions;
    p.colP = (std::uint32_t)colP;
    p.colV = (std::uint32_t)colV;
    p.colForce = (std::uint32_t)colForce;
    p.colMass = (std::uint32_t)std::max(colMass, 0);
    p.colScale = selected.colScale;
    p.colOrigin = (std::uint32_t)state.originColumn();
    p.colId = (std::uint32_t)std::max(colId, 0);
    p.tokens = selected.tokens;
    p.targetCount = tables.count;
    p.binnedCount = tables.binned;
    p.lookupCount = (std::uint32_t)(tables.lookup.size() / 2);
    p.nx = tables.cells[0];
    p.ny = tables.cells[1];
    p.nz = tables.cells[2];
    for (std::size_t c = 0; c < 3; ++c) {
        p.origin[c] = tables.origin[c];
        p.cellsPerUnit[c] = tables.cellsPerUnit[c];
    }
    const double spring[2] = { params.strength, params.damping };
    for (std::size_t k = 0; k < 2; ++k) {
        std::uint64_t bits;
        std::memcpy(&bits, &spring[k], sizeof(bits));
        p.spring[2 * k] = (std::uint32_t)bits;
        p.spring[2 * k + 1] = (std::uint32_t)(bits >> 32);
    }

    gpu::GpuBuffer* targetBuffer = nullptr;
    gpu::GpuBuffer* cellBuffer = nullptr;
    gpu::GpuBuffer* edgeBuffer = nullptr;
    gpu::GpuBuffer* lookupBuffer = nullptr;
    gpu::GpuStatus st = uploadWords(context, std::span<const std::uint32_t>(tables.targets), targetBuffer);
    if (st && targetBuffer) {
        st = uploadWords(context, std::span<const std::uint32_t>(tables.cellStarts), cellBuffer);
    }
    if (st && cellBuffer) {
        st = uploadWords(context, std::span<const float>(tables.edges), edgeBuffer);
    }
    if (st && edgeBuffer) {
        st = uploadWords(context, std::span<const std::uint32_t>(tables.lookup), lookupBuffer);
    }
    if (st && !lookupBuffer) {
        setGpuError(error, "the GPU has no room for the attraction's targets");

        return eParticleGpuFailed;
    }
    for (std::size_t i = 0; st && i < state.chunkCount(); ++i) {
        const ParticleGpuChunk chunk = state.chunk(i);
        const gpu::GpuBuffer* const buffers[] = { chunk.data, chunk.meta, selected.program, selected.staticDoubles, targetBuffer, cellBuffer, edgeBuffer, lookupBuffer };
        AttractGpuParams cp = p;
        cp.bound = chunk.bound;
        cp.stride = chunk.capacity;
        for (std::size_t first = 0; st && first < chunk.bound; first += kBand) {
            cp.first = (std::uint32_t)first;
            const std::uint32_t threads = (std::uint32_t)std::min<std::size_t>(kBand, chunk.bound - first);
            st = context.dispatch(gpu::GpuKernelId::particleattract_spring, std::span<const gpu::GpuBuffer* const>(buffers), std::as_bytes(std::span(&cp, 1)), { threads, 1u, 1u });
        }
    }
    if (st) {
        context.computeBarrier();
        const std::uint64_t work = p.mode == eAttractModeNearest ? kNearestWork : kSpringWork;
        st = context.chargeWork(std::uint64_t(state.liveBound()) * (work + selected.tokens));
    }
    if (!st) {
        setGpuError(error, std::string("the GPU attraction could not be recorded") + (st.message.empty() ? std::string() : ": " + st.message));

        return st.aborted ? eParticleGpuAborted : eParticleGpuFailed;
    }

    return eParticleGpuDone;
} // ParticleAttract::recordGpu

#endif // NATRON_HAVE_GPU

bool
ParticleAttract::gpuFormRuns(double time,
                             ViewSpec view,
                             std::string* reason) const
{
    return commonGpuFormRuns(time, view, reason);
}

bool
ParticleAttract::gpuReadsSideInputs(double time,
                                    ViewSpec view) const
{
    return readParams(time, view).mode == eParticleAttractModeTargets;
}

ParticleGpuStatusEnum
ParticleAttract::recordGpuForm(ParticleGpuState& state,
                               gpu::GpuRecordContext& context,
                               double time,
                               ViewSpec view,
                               bool byPassCache,
                               std::string* error) const
{
    const ParticleForceCommonParams common = readCommonParams(time, view);
    const ParticleAttractParams params = readParams(time, view);
    GeoDetailConstPtr targets;
    if (common.enable && (params.mode == eParticleAttractModeTargets)) {
        // The solver opens the substep's context on this thread for the inputs to evaluate under.
        RenderContextPtr renderContext;
        ActionContextScope::current(&renderContext);
        const ViewIdx viewIdx = view.isAll() ? ViewIdx(0) : ViewIdx(view.value());
        const EffectInstancePtr input = getInput(1);
        const auto evaluate = [&](double t,
                                  GeoDetailConstPtr* detail) {
            if (!input || !input->producesGeometryData()) {
                return eRenderRoIRetCodeOk;
            }
            std::string inputError;
            const RenderRoIRetCode code = input->evaluateGeometry(EvaluateGeometryArgs(t, viewIdx, byPassCache, renderContext), detail, &inputError);
            if (code != eRenderRoIRetCodeOk) {
                setGpuError(error, (code == eRenderRoIRetCodeAborted) ? std::string("aborted") : inputError);
            }

            return code;
        };
        const double before = std::floor(time);
        const double after = std::ceil(time);
        GeoDetailConstPtr first;
        GeoDetailConstPtr second;
        RenderRoIRetCode code = evaluate(before, &first);
        if ((code == eRenderRoIRetCodeOk) && (after != before)) {
            code = evaluate(after, &second);
        } else {
            second = first;
        }
        if (code != eRenderRoIRetCodeOk) {
            return code == eRenderRoIRetCodeAborted ? eParticleGpuAborted : eParticleGpuFailed;
        }
        targets = particleEmitInterpolate(first, second, time - before);
    }

    return recordGpu(state, context, common, params, targets.get(), error);
}

ParticleAttract::ParticleAttract(NodePtr node)
    : ParticleForceNode(node)
{
}

ParticleAttract::~ParticleAttract()
{
}

const NodeSpec*
ParticleAttract::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
ParticleAttract::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the pull"));

    const ParticleAttractParams defaults;
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("goal", tr("Goal").toStdString(),
                                       tr("Pulls every particle to the Goal position.").toStdString()));
        options.push_back(ChoiceOption("targets", tr("Targets").toStdString(),
                                       tr("Pulls each particle to a point of the Targets input, chosen by Match.").toStdString()));
        _mode = geoOpsAddChoiceKnob(this, page, tr("Mode"), kParticleAttractParamMode,
                                    tr("What the particles are pulled to."), options, (int)defaults.mode);
    }
    _goal = geoOpsAddDoubleKnob(this, page, tr("Goal"), kParticleAttractParamGoal,
                                tr("The position every particle is pulled to in Goal mode. It can be animated; the "
                                   "particles follow it through the substeps."),
                                3, 0., -10., 10.);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("id", tr("Id").toStdString(),
                                       tr("The target whose id attribute equals the particle's id. Without an id "
                                          "attribute, a point's number is its id. A particle with no such target is "
                                          "left alone.")
                                           .toStdString()));
        options.push_back(ChoiceOption("nearest", tr("Nearest").toStdString(),
                                       tr("The target point nearest the particle, at each substep.").toStdString()));
        _match = geoOpsAddChoiceKnob(this, page, tr("Match"), kParticleAttractParamMatch,
                                     tr("How each particle picks its target point in Targets mode."), options, (int)defaults.match);
    }
    _strength = geoOpsAddDoubleKnob(this, page, tr("Strength"), kParticleAttractParamStrength,
                                    tr("The force per unit of distance between a particle and its target. Higher values "
                                       "pull harder; values large against mass / substep length overshoot, so add "
                                       "substeps on ParticleSolverEnd."),
                                    1, defaults.strength, 0., 20.);
    _damping = geoOpsAddDoubleKnob(this, page, tr("Damping"), kParticleAttractParamDamping,
                                   tr("The force per unit of velocity against the particle's motion, so it settles on "
                                      "its target instead of swinging about it. 2 * sqrt(Strength * mass) settles fastest "
                                      "without overshooting; less swings, more creeps."),
                                   1, defaults.damping, 0., 20.);

    updateVisibility();
}

void
ParticleAttract::updateVisibility()
{
    const KnobChoicePtr mode = _mode.lock();
    if (!mode) {
        return;
    }
    const bool goal = mode->getValue() == (int)eParticleAttractModeGoal;
    if (const KnobDoublePtr knob = _goal.lock()) {
        knob->setSecret(!goal);
    }
    if (const KnobChoicePtr knob = _match.lock()) {
        knob->setSecret(goal);
    }
}

void
ParticleAttract::onKnobsLoaded()
{
    updateVisibility();
}

bool
ParticleAttract::knobChanged(KnobI* k,
                             ValueChangedReasonEnum /*reason*/,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr mode = _mode.lock();
    if (mode && (k == mode.get())) {
        updateVisibility();

        return true;
    }

    return false;
}

FramesNeededMap
ParticleAttract::getFramesNeeded(double time,
                                 ViewIdx view)
{
    FramesNeededMap frames = NativeEffectBase::getFramesNeeded(time, view);
    FramesNeededMap::iterator targets = frames.find(1);

    // A substep falls between frames: the targets are read at the frames on either side.
    if (targets != frames.end()) {
        std::vector<RangeD> ranges;
        RangeD before;
        before.min = before.max = std::floor(time);
        ranges.push_back(before);
        if (std::ceil(time) != std::floor(time)) {
            RangeD after;
            after.min = after.max = std::ceil(time);
            ranges.push_back(after);
        }
        targets->second.clear();
        targets->second[view] = ranges;
    }

    return frames;
}

ParticleAttractParams
ParticleAttract::readParams(double time,
                            ViewSpec view) const
{
    using GeoAttribOps::valueAt;

    ParticleAttractParams p;
    const int mode = valueAt<KnobChoice, int>(_mode, (int)p.mode, time, view);
    p.mode = mode == (int)eParticleAttractModeTargets ? eParticleAttractModeTargets : eParticleAttractModeGoal;
    for (int d = 0; d < 3; ++d) {
        p.goal[(std::size_t)d] = valueAt<KnobDouble, double>(_goal, p.goal[(std::size_t)d], time, view, d);
    }
    const int match = valueAt<KnobChoice, int>(_match, (int)p.match, time, view);
    p.match = match == (int)eParticleAttractMatchNearest ? eParticleAttractMatchNearest : eParticleAttractMatchId;
    p.strength = valueAt<KnobDouble, double>(_strength, p.strength, time, view);
    p.damping = valueAt<KnobDouble, double>(_damping, p.damping, time, view);

    return p;
}

StatusEnum
ParticleAttract::renderGeometry(const GeoRenderActionArgs& args,
                                GeoDetailConstPtr* outputDetail,
                                std::string* errorMessage)
{
    const ParticleForceCommonParams common = readCommonParams(args.time, args.view);
    const ParticleAttractParams p = readParams(args.time, args.view);

    GeoDetailConstPtr targets;
    if (p.mode == eParticleAttractModeTargets) {
        const double before = std::floor(args.time);
        const double after = std::ceil(args.time);
        const GeoDetailConstPtr first = args.getInputDetail(1, before);
        const GeoDetailConstPtr second = (after != before) ? args.getInputDetail(1, after) : first;
        targets = particleEmitInterpolate(first, second, args.time - before);
    }

    return renderForce(args, [&](GeoDetailBuilder& builder, ParticleForceResult* result, std::string* error) { return apply(builder, common, p, targets.get(), result, error); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
