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

#include "SparseTileResize.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

#include "Engine/Geo/GeoPage.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::size_t kMinParallelSlots = 2;
constexpr std::size_t kMinParallelVoxels = 1024;
constexpr int kTileMask = kSparseTileDim - 1;
constexpr std::size_t kNone = std::numeric_limits<std::size_t>::max();

struct TileRange {
    bool valid = false;
    int lo[3] = { 0, 0, 0 };
    int hi[3] = { -1, -1, -1 };
};

// Voxel bounds are doubles: whole numbers, exact while they could still name a representable tile.
struct SlotSeed {
    bool hasReference = false;
    bool hasExtra = false;
    // The union of every reference voxel's padded box.
    double lo[3] = { 0., 0., 0. };
    double hi[3] = { 0., 0., 0. };
    // The largest padding, in voxels, any reference voxel takes on each side.
    double neg[3] = { 0., 0., 0. };
    double pos[3] = { 0., 0., 0. };
};

struct TileBox {
    SparseTileCoord lo;
    SparseTileCoord hi;
};

bool
validLength(double v)
{
    return std::isfinite(v) && v >= 0.;
}

void
validate(const SparseTileResizeSettings& s)
{
    if (!validLength(s.padding) || !validLength(s.falloff) || !validLength(s.blendwidth) || !validLength(s.minPadding) || !validLength(s.maxPadding) || !validLength(s.expansionRate) || !validLength(s.tangentialRate)) {
        throw std::invalid_argument("sparse tile resize lengths and rates must be finite and non-negative");
    }
    for (int a = 0; a < 3; ++a) {
        if (!std::isfinite(s.center[a]) || !validLength(s.size[a])) {
            throw std::invalid_argument("sparse tile resize size must be non-negative and center finite");
        }
    }
    if (s.dense && !s.limitMaximumSize) {
        throw std::invalid_argument("sparse tile resize dense mode needs a maximum size");
    }
}

std::vector<int>
resolveFields(const SparseTileField& field,
              const std::vector<std::string>& names)
{
    std::vector<int> out;
    for (const std::string& n : names) {
        const int f = field.scalarFieldIndex(n);
        if (f < 0) {
            throw std::invalid_argument("sparse tile resize: unknown scalar field " + n);
        }
        out.push_back(f);
    }

    return out;
}

bool
voxelIndexRepresentable(double v)
{
    const double t = std::floor(v / kSparseTileDim);

    return t >= kSparseTileCoordMin && t <= kSparseTileCoordMax;
}

[[noreturn]] void
throwUnrepresentable(double v,
                     const char* what)
{
    throw std::invalid_argument(std::string("sparse tile resize: the ") + what + " reaches voxel index " + std::to_string(v)
                                + ", outside the tiles whose voxel indices fit 32 bits");
}

std::int32_t
tileOfVoxelIndex(double v,
                 const char* what)
{
    if (!voxelIndexRepresentable(v)) {
        throwUnrepresentable(v, what);
    }

    return static_cast<std::int32_t>(std::floor(v / kSparseTileDim));
}

TileRange
boxTileRange(const SparseTileField& field,
             const SparseTileResizeSettings& s)
{
    TileRange r;
    SparseTileVec3d wlo, whi;
    for (int a = 0; a < 3; ++a) {
        wlo[a] = s.center[a] - 0.5 * s.size[a];
        whi[a] = s.center[a] + 0.5 * s.size[a];
    }
    const SparseTileVec3d ilo = field.worldToIndex(wlo);
    const SparseTileVec3d ihi = field.worldToIndex(whi);
    for (int a = 0; a < 3; ++a) {
        const double vlo = std::ceil(std::min(ilo[a], ihi[a]));
        const double vhi = std::floor(std::max(ilo[a], ihi[a]));
        if (!(vhi >= vlo)) {
            return r;
        }
        r.lo[a] = tileOfVoxelIndex(vlo, "maximum size box");
        r.hi[a] = tileOfVoxelIndex(vhi, "maximum size box");
    }
    r.valid = true;

    return r;
}

bool
clipBox(const int lo[3],
        const int hi[3],
        const TileRange* clip,
        TileBox& out)
{
    int a0[3], a1[3];
    for (int a = 0; a < 3; ++a) {
        a0[a] = clip ? std::max(lo[a], clip->lo[a]) : lo[a];
        a1[a] = clip ? std::min(hi[a], clip->hi[a]) : hi[a];
        if (a1[a] < a0[a]) {
            return false;
        }
    }
    out.lo = { a0[0], a0[1], a0[2] };
    out.hi = { a1[0], a1[1], a1[2] };

    return true;
}

// The sorted union of @p boxes. Each box adds its z interval to every (x, y) column it covers, so
// the work grows with the boxes' xy footprints and the output rather than their volumes.
std::vector<SparseTileCoord>
unionOfBoxes(const std::vector<TileBox>& boxes)
{
    typedef std::pair<std::int32_t, std::int32_t> Interval;
    std::unordered_map<std::uint64_t, std::vector<Interval>> columns;
    for (const TileBox& b : boxes) {
        for (std::int32_t x = b.lo.x; x <= b.hi.x; ++x) {
            for (std::int32_t y = b.lo.y; y <= b.hi.y; ++y) {
                const std::uint64_t key = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) | static_cast<std::uint32_t>(y);
                columns[key].emplace_back(b.lo.z, b.hi.z);
            }
        }
    }

    std::vector<std::pair<SparseTileCoord, std::vector<Interval>*>> sorted;
    sorted.reserve(columns.size());
    for (auto& column : columns) {
        const SparseTileCoord c { static_cast<std::int32_t>(static_cast<std::uint32_t>(column.first >> 32)), static_cast<std::int32_t>(static_cast<std::uint32_t>(column.first)), 0 };
        sorted.emplace_back(c, &column.second);
    }
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

    std::vector<SparseTileCoord> out;
    for (const auto& column : sorted) {
        std::vector<Interval>& intervals = *column.second;
        std::sort(intervals.begin(), intervals.end());
        std::int64_t next = std::numeric_limits<std::int64_t>::min();
        for (const Interval& iv : intervals) {
            for (std::int64_t z = std::max<std::int64_t>(iv.first, next); z <= iv.second; ++z) {
                out.push_back({ column.first.x, column.first.y, static_cast<std::int32_t>(z) });
            }
            next = std::max<std::int64_t>(next, static_cast<std::int64_t>(iv.second) + 1);
        }
    }

    return out;
}

void
appendRange(const int lo[3],
            const int hi[3],
            std::vector<SparseTileCoord>& out)
{
    for (int x = lo[0]; x <= hi[0]; ++x) {
        for (int y = lo[1]; y <= hi[1]; ++y) {
            for (int z = lo[2]; z <= hi[2]; ++z) {
                out.push_back({ x, y, z });
            }
        }
    }
}

double
effectivePadding(const SparseTileResizeSettings& s)
{
    return s.expandByVelocity ? std::min(s.padding, s.maxPadding) : s.padding;
}

double
effectiveMinPadding(const SparseTileResizeSettings& s)
{
    return std::min(s.minPadding, s.maxPadding);
}

double
velocityWeight(double distance,
               double band,
               double falloff)
{
    if (distance >= band) {
        return 0.;
    }

    return std::min(1. - distance / band, std::exp(-falloff * distance));
}

constexpr int kFaceDeltas[6][3] = { { -1, 0, 0 }, { 1, 0, 0 }, { 0, -1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 } };

std::size_t
extrapolateVelocity(SparseTileField& field,
                    const SparseTileResizeSettings& s)
{
    const SparseTileTopology& vt = field.velocityTopology();
    const std::vector<std::int32_t>& prev = field.velocityPreviousSlots();
    const std::size_t tileTotal = vt.tileCount();
    const std::size_t total = tileTotal * kSparseTileVoxels;
    const double vs = field.velocityVoxelSize();
    const double band = s.blendwidth * effectivePadding(s);
    const double reach = band / vs;
    const int maxLayers = reach >= static_cast<double>(INT_MAX) ? INT_MAX : static_cast<int>(std::ceil(reach));
    if (tileTotal == 0 || maxLayers <= 0) {
        return 0;
    }

    std::vector<std::int32_t> dist(total, -1);
    bool anyKnown = false;
    bool anyNew = false;
    for (std::size_t slot = 0; slot < tileTotal; ++slot) {
        if (prev[slot] >= 0) {
            anyKnown = true;
            std::fill(dist.begin() + static_cast<std::ptrdiff_t>(slot * kSparseTileVoxels), dist.begin() + static_cast<std::ptrdiff_t>((slot + 1) * kSparseTileVoxels), 0);
        } else {
            anyNew = true;
        }
    }
    if (!anyKnown || !anyNew) {
        return 0;
    }

    std::vector<float> ext[3];
    for (int c = 0; c < 3; ++c) {
        ext[c].assign(field.velocityData(c), field.velocityData(c) + total);
    }

    const auto neighbourOf = [&vt](std::size_t idx, int face) -> std::size_t {
        const std::size_t slot = idx / kSparseTileVoxels;
        const int off = static_cast<int>(idx % kSparseTileVoxels);
        const int nx = (off >> 6) + kFaceDeltas[face][0];
        const int ny = ((off >> 3) & kTileMask) + kFaceDeltas[face][1];
        const int nz = (off & kTileMask) + kFaceDeltas[face][2];
        const std::int32_t ns = vt.neighbour(static_cast<std::int32_t>(slot), nx >> kSparseTileLog2, ny >> kSparseTileLog2, nz >> kSparseTileLog2);
        if (ns < 0) {
            return kNone;
        }

        return static_cast<std::size_t>(ns) * kSparseTileVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(nx & kTileMask, ny & kTileMask, nz & kTileMask));
    };

    // Layer 0 of the front: the faces of kept tiles that touch an entering tile.
    std::vector<std::size_t> front;
    for (std::size_t slot = 0; slot < tileTotal; ++slot) {
        if (prev[slot] < 0) {
            continue;
        }
        for (int face = 0; face < 6; ++face) {
            const std::int32_t ns = vt.neighbour(static_cast<std::int32_t>(slot), kFaceDeltas[face][0], kFaceDeltas[face][1], kFaceDeltas[face][2]);
            if (ns < 0 || prev[static_cast<std::size_t>(ns)] >= 0) {
                continue;
            }
            const int axis = face / 2;
            const int plane = kFaceDeltas[face][axis] < 0 ? 0 : kTileMask;
            for (int u = 0; u < kSparseTileDim; ++u) {
                for (int w = 0; w < kSparseTileDim; ++w) {
                    int xyz[3];
                    xyz[axis] = plane;
                    xyz[(axis + 1) % 3] = u;
                    xyz[(axis + 2) % 3] = w;
                    front.push_back(slot * kSparseTileVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(xyz[0], xyz[1], xyz[2])));
                }
            }
        }
    }
    std::sort(front.begin(), front.end());
    front.erase(std::unique(front.begin(), front.end()), front.end());

    // Each layer is the sorted set of unreached voxels next to the previous one, and its values
    // read only voxels reached before it, so the result does not depend on the thread count.
    std::vector<std::size_t> candidates;
    for (int layer = 1; layer <= maxLayers && !front.empty(); ++layer) {
        candidates.assign(front.size() * 6, kNone);
        geoParallelFor(front.size(), [&](std::size_t i) {
            for (int face = 0; face < 6; ++face) {
                const std::size_t n = neighbourOf(front[i], face);
                if (n != kNone && dist[n] < 0) {
                    candidates[i * 6 + static_cast<std::size_t>(face)] = n;
                }
            } }, kMinParallelVoxels);
        candidates.erase(std::remove(candidates.begin(), candidates.end(), kNone), candidates.end());
        std::sort(candidates.begin(), candidates.end());
        candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());

        geoParallelFor(candidates.size(), [&](std::size_t i) {
            const std::size_t idx = candidates[i];
            float sum[3] = { 0.f, 0.f, 0.f };
            int n = 0;
            for (int face = 0; face < 6; ++face) {
                const std::size_t nidx = neighbourOf(idx, face);
                if (nidx == kNone || dist[nidx] < 0) {
                    continue;
                }
                for (int c = 0; c < 3; ++c) {
                    sum[c] += ext[c][nidx];
                }
                ++n;
            }
            for (int c = 0; c < 3; ++c) {
                ext[c][idx] = sum[c] / static_cast<float>(n);
            } }, kMinParallelVoxels);
        for (std::size_t idx : candidates) {
            dist[idx] = layer;
        }
        front.swap(candidates);
    }

    std::size_t extrapolated = 0;
    const SparseTileVec3f bg = field.velocityBackground();
    for (std::size_t v = 0; v < total; ++v) {
        if (dist[v] <= 0) {
            continue;
        }
        const float w = static_cast<float>(velocityWeight(static_cast<double>(dist[v]) * vs, band, s.falloff));
        for (int c = 0; c < 3; ++c) {
            const float b = bg[static_cast<std::size_t>(c)];
            field.velocityData(c)[v] = b + w * (ext[c][v] - b);
        }
        ++extrapolated;
    }

    return extrapolated;
}

} // namespace

std::vector<SparseTileCoord>
sparseTileResizeActiveSet(const SparseTileField& field,
                          const SparseTileResizeSettings& s)
{
    validate(s);
    const std::vector<int> refs = resolveFields(field, s.referenceFields);
    const std::vector<int> extras = resolveFields(field, s.extraFields);

    TileRange box;
    if (s.limitMaximumSize) {
        box = boxTileRange(field, s);
        if (!box.valid) {
            return {};
        }
    }
    const TileRange* clip = s.limitMaximumSize ? &box : nullptr;

    std::vector<SparseTileCoord> out;
    if (s.dense) {
        appendRange(box.lo, box.hi, out);

        return out;
    }

    const double vox = field.voxelSize();
    const double minPad = effectiveMinPadding(s);
    const std::size_t tileTotal = field.tileCount();
    std::vector<SlotSeed> seeds(tileTotal);

    field.forEachTile([&](std::int32_t slot) {
        SlotSeed& seed = seeds[static_cast<std::size_t>(slot)];
        const SparseTileCoord tc = field.topology().coordOf(slot);
        const int base[3] = { tc.x * kSparseTileDim, tc.y * kSparseTileDim, tc.z * kSparseTileDim };
        const std::size_t off0 = static_cast<std::size_t>(slot) * kSparseTileVoxels;

        for (int f : extras) {
            const float* data = field.scalarData(f) + off0;
            const float bg = field.scalarBackground(f);
            for (int v = 0; v < kSparseTileVoxels && !seed.hasExtra; ++v) {
                seed.hasExtra = data[v] != bg;
            }
        }

        if (refs.empty()) {
            return;
        }
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const std::size_t off = static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                    bool above = false;
                    for (int f : refs) {
                        if (field.scalarData(f)[off0 + off] > s.referenceThreshold) {
                            above = true;
                            break;
                        }
                    }
                    if (!above) {
                        continue;
                    }
                    const int p[3] = { base[0] + x, base[1] + y, base[2] + z };
                    double pos[3], neg[3];
                    if (s.expandByVelocity) {
                        const SparseTileVec3f vel = field.sampleVelocity(field.indexToWorld({ static_cast<double>(p[0]), static_cast<double>(p[1]), static_cast<double>(p[2]) }));
                        const double speed = std::sqrt(static_cast<double>(vel[0]) * vel[0] + static_cast<double>(vel[1]) * vel[1] + static_cast<double>(vel[2]) * vel[2]);
                        const double forward = std::clamp(minPad + s.expansionRate * speed, minPad, s.maxPadding);
                        const double lateral = std::clamp(minPad + s.tangentialRate * speed, minPad, s.maxPadding);
                        for (int a = 0; a < 3; ++a) {
                            const double dir = speed > 0. ? vel[static_cast<std::size_t>(a)] / speed : 0.;
                            const double tangent = lateral * std::sqrt(std::max(0., 1. - dir * dir));
                            pos[a] = std::ceil(std::max({ minPad, tangent, forward * std::max(dir, 0.) }) / vox);
                            neg[a] = std::ceil(std::max({ minPad, tangent, forward * std::max(-dir, 0.) }) / vox);
                        }
                    } else {
                        for (int a = 0; a < 3; ++a) {
                            pos[a] = neg[a] = std::ceil(s.padding / vox);
                        }
                    }
                    for (int a = 0; a < 3; ++a) {
                        const double lo = p[a] - neg[a];
                        const double hi = p[a] + pos[a];
                        if (!seed.hasReference) {
                            seed.lo[a] = lo;
                            seed.hi[a] = hi;
                            seed.neg[a] = neg[a];
                            seed.pos[a] = pos[a];
                        } else {
                            seed.lo[a] = std::min(seed.lo[a], lo);
                            seed.hi[a] = std::max(seed.hi[a], hi);
                            seed.neg[a] = std::max(seed.neg[a], neg[a]);
                            seed.pos[a] = std::max(seed.pos[a], pos[a]);
                        }
                    }
                    seed.hasReference = true;
                }
            }
        }
    });

    // At most two boxes per slot: its extra-field tile and its padded reference box.
    std::vector<TileBox> slotBoxes(tileTotal * 2);
    std::vector<std::uint8_t> hasBox(tileTotal * 2, 0);
    // The loop body may run on pool threads, so an unrepresentable bound is recorded and thrown here.
    std::vector<double> unrepresentable(tileTotal, 0.);
    std::vector<std::uint8_t> isUnrepresentable(tileTotal, 0);
    geoParallelFor(tileTotal, [&](std::size_t slot) {
        const SlotSeed& seed = seeds[slot];
        const SparseTileCoord tc = field.topology().coordOf(static_cast<std::int32_t>(slot));
        if (seed.hasExtra) {
            const int e[3] = { tc.x, tc.y, tc.z };
            hasBox[slot * 2] = clipBox(e, e, clip, slotBoxes[slot * 2]);
        }
        if (!seed.hasReference) {
            return;
        }
        const int t[3] = { tc.x, tc.y, tc.z };
        int tlo[3], thi[3];
        for (int a = 0; a < 3; ++a) {
            double lo = seed.lo[a];
            double hi = seed.hi[a];
            if (s.resizeInFullTiles) {
                lo = static_cast<double>(t[a]) * kSparseTileDim - seed.neg[a];
                hi = static_cast<double>(t[a]) * kSparseTileDim + (kSparseTileDim - 1) + seed.pos[a];
            }
            for (double v : { lo, hi }) {
                if (!voxelIndexRepresentable(v)) {
                    unrepresentable[slot] = v;
                    isUnrepresentable[slot] = 1;
                    return;
                }
            }
            tlo[a] = static_cast<std::int32_t>(std::floor(lo / kSparseTileDim));
            thi[a] = static_cast<std::int32_t>(std::floor(hi / kSparseTileDim));
        }
        hasBox[slot * 2 + 1] = clipBox(tlo, thi, clip, slotBoxes[slot * 2 + 1]); }, kMinParallelSlots);

    for (std::size_t slot = 0; slot < tileTotal; ++slot) {
        if (isUnrepresentable[slot]) {
            throwUnrepresentable(unrepresentable[slot], "padded reference region");
        }
    }

    std::vector<TileBox> boxes;
    for (std::size_t i = 0; i < slotBoxes.size(); ++i) {
        if (hasBox[i]) {
            boxes.push_back(slotBoxes[i]);
        }
    }

    return unionOfBoxes(boxes);
}

SparseTileResizeResult
sparseTileResize(SparseTileField& field,
                 const SparseTileResizeSettings& s)
{
    std::vector<SparseTileCoord> target = sparseTileResizeActiveSet(field, s);
    const std::size_t before = field.tileCount();

    field.setActiveTiles(std::move(target));

    SparseTileResizeResult result;
    for (std::int32_t p : field.previousSlots()) {
        if (p < 0) {
            ++result.tilesAdded;
        }
    }
    result.tilesRemoved = before - (field.tileCount() - result.tilesAdded);
    if (s.extrapolateVelocityIntoNewTiles) {
        result.velocityVoxelsExtrapolated = extrapolateVelocity(field, s);
    }

    return result;
}

NATRON_NAMESPACE_EXIT
