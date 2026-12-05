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
#include <stdexcept>
#include <utility>

#include "Engine/Geo/GeoPage.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::size_t kMinParallelSlots = 2;

struct TileRange {
    bool valid = false;
    int lo[3] = { 0, 0, 0 };
    int hi[3] = { -1, -1, -1 };
};

struct SlotSeed {
    bool hasReference = false;
    bool hasExtra = false;
    int lo[3] = { 0, 0, 0 };
    int hi[3] = { 0, 0, 0 };
    double speed = 0.;
    double dir[3] = { 0., 0., 0. };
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
        if (!(vhi >= vlo) || std::abs(vlo) > 1e9 || std::abs(vhi) > 1e9) {
            return r;
        }
        r.lo[a] = static_cast<int>(vlo) >> kSparseTileLog2;
        r.hi[a] = static_cast<int>(vhi) >> kSparseTileLog2;
    }
    r.valid = true;

    return r;
}

void
appendRange(const int lo[3],
            const int hi[3],
            const TileRange* clip,
            std::vector<SparseTileCoord>& out)
{
    int a0[3], a1[3];
    for (int a = 0; a < 3; ++a) {
        a0[a] = clip ? std::max(lo[a], clip->lo[a]) : lo[a];
        a1[a] = clip ? std::min(hi[a], clip->hi[a]) : hi[a];
        if (a1[a] < a0[a]) {
            return;
        }
    }
    for (int x = a0[0]; x <= a1[0]; ++x) {
        for (int y = a0[1]; y <= a1[1]; ++y) {
            for (int z = a0[2]; z <= a1[2]; ++z) {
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
    std::vector<std::uint8_t> mark(total);
    std::vector<std::size_t> reached(tileTotal);

    for (int layer = 1; layer <= maxLayers; ++layer) {
        std::fill(mark.begin(), mark.end(), 0);
        geoParallelFor(tileTotal, [&](std::size_t slot) {
            if (prev[slot] >= 0) {
                return;
            }
            for (int x = 0; x < kSparseTileDim; ++x) {
                for (int y = 0; y < kSparseTileDim; ++y) {
                    for (int z = 0; z < kSparseTileDim; ++z) {
                        const std::size_t idx = slot * kSparseTileVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                        if (dist[idx] >= 0) {
                            continue;
                        }
                        float sum[3] = { 0.f, 0.f, 0.f };
                        int n = 0;
                        for (const auto& d : kFaceDeltas) {
                            const int nx = x + d[0], ny = y + d[1], nz = z + d[2];
                            const int tx = nx < 0 ? -1 : (nx >= kSparseTileDim ? 1 : 0);
                            const int ty = ny < 0 ? -1 : (ny >= kSparseTileDim ? 1 : 0);
                            const int tz = nz < 0 ? -1 : (nz >= kSparseTileDim ? 1 : 0);
                            const std::int32_t ns = vt.neighbour(static_cast<std::int32_t>(slot), tx, ty, tz);
                            if (ns < 0) {
                                continue;
                            }
                            const std::size_t nidx = static_cast<std::size_t>(ns) * kSparseTileVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(nx & 7, ny & 7, nz & 7));
                            if (dist[nidx] < 0) {
                                continue;
                            }
                            for (int c = 0; c < 3; ++c) {
                                sum[c] += ext[c][nidx];
                            }
                            ++n;
                        }
                        if (n > 0) {
                            for (int c = 0; c < 3; ++c) {
                                ext[c][idx] = sum[c] / static_cast<float>(n);
                            }
                            mark[idx] = 1;
                        }
                    }
                }
            } }, kMinParallelSlots);

        geoParallelFor(tileTotal, [&](std::size_t slot) {
            std::size_t count = 0;
            for (std::size_t v = slot * kSparseTileVoxels; v < (slot + 1) * kSparseTileVoxels; ++v) {
                if (mark[v]) {
                    dist[v] = layer;
                    ++count;
                }
            }
            reached[slot] = count; }, kMinParallelSlots);

        std::size_t progress = 0;
        for (std::size_t c : reached) {
            progress += c;
        }
        if (progress == 0) {
            break;
        }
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
        appendRange(box.lo, box.hi, nullptr, out);

        return out;
    }

    const double vox = field.voxelSize();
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
                    if (!seed.hasReference) {
                        for (int a = 0; a < 3; ++a) {
                            seed.lo[a] = seed.hi[a] = p[a];
                        }
                        seed.hasReference = true;
                    } else {
                        for (int a = 0; a < 3; ++a) {
                            seed.lo[a] = std::min(seed.lo[a], p[a]);
                            seed.hi[a] = std::max(seed.hi[a], p[a]);
                        }
                    }
                    if (s.expandByVelocity) {
                        const SparseTileVec3f vel = field.sampleVelocity(field.indexToWorld({ static_cast<double>(p[0]), static_cast<double>(p[1]), static_cast<double>(p[2]) }));
                        const double speed = std::sqrt(static_cast<double>(vel[0]) * vel[0] + static_cast<double>(vel[1]) * vel[1] + static_cast<double>(vel[2]) * vel[2]);
                        if (speed > seed.speed) {
                            seed.speed = speed;
                            for (int a = 0; a < 3; ++a) {
                                seed.dir[a] = vel[static_cast<std::size_t>(a)] / speed;
                            }
                        }
                    }
                }
            }
        }
    });

    std::vector<std::vector<SparseTileCoord>> perSlot(tileTotal);
    geoParallelFor(tileTotal, [&](std::size_t slot) {
        const SlotSeed& seed = seeds[slot];
        const SparseTileCoord tc = field.topology().coordOf(static_cast<std::int32_t>(slot));
        std::vector<SparseTileCoord>& mine = perSlot[slot];
        if (seed.hasExtra) {
            const int e[3] = { tc.x, tc.y, tc.z };
            appendRange(e, e, clip, mine);
        }
        if (!seed.hasReference) {
            return;
        }
        int lo[3] = { seed.lo[0], seed.lo[1], seed.lo[2] };
        int hi[3] = { seed.hi[0], seed.hi[1], seed.hi[2] };
        if (s.resizeInFullTiles) {
            lo[0] = tc.x * kSparseTileDim;
            lo[1] = tc.y * kSparseTileDim;
            lo[2] = tc.z * kSparseTileDim;
            for (int a = 0; a < 3; ++a) {
                hi[a] = lo[a] + kSparseTileDim - 1;
            }
        }

        double pos[3], neg[3];
        if (s.expandByVelocity) {
            const double minPad = effectiveMinPadding(s);
            const double forward = std::clamp(minPad + s.expansionRate * seed.speed, minPad, s.maxPadding);
            const double lateral = std::clamp(minPad + s.tangentialRate * seed.speed, minPad, s.maxPadding);
            for (int a = 0; a < 3; ++a) {
                const double tangent = lateral * std::sqrt(std::max(0., 1. - seed.dir[a] * seed.dir[a]));
                pos[a] = std::max({ minPad, tangent, forward * std::max(seed.dir[a], 0.) });
                neg[a] = std::max({ minPad, tangent, forward * std::max(-seed.dir[a], 0.) });
            }
        } else {
            for (int a = 0; a < 3; ++a) {
                pos[a] = neg[a] = s.padding;
            }
        }

        int tlo[3], thi[3];
        for (int a = 0; a < 3; ++a) {
            lo[a] -= static_cast<int>(std::ceil(neg[a] / vox));
            hi[a] += static_cast<int>(std::ceil(pos[a] / vox));
            tlo[a] = lo[a] >> kSparseTileLog2;
            thi[a] = hi[a] >> kSparseTileLog2;
        }
        appendRange(tlo, thi, clip, mine); }, kMinParallelSlots);

    for (const std::vector<SparseTileCoord>& v : perSlot) {
        out.insert(out.end(), v.begin(), v.end());
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());

    return out;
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
