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

#include "PopInteract.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <QtCore/QString>
#include <QtCore/QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/Geo/GeoHashGrid.h"
#include "Engine/Geo/GeoPage.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/ParallelRenderArgs.h"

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
                  const PopInteractParams& params,
                  double reach,
                  bool attracts,
                  const PopInteract::AbortFunc& aborted,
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
PopInteract::apply(GeoDetailBuilder& builder,
                   const PopForceCommonParams& common,
                   const PopInteractParams& params,
                   PopForceResult* result,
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
    if (!PopForceCommon::preparePoints(builder, error)) {
        return false;
    }

    const GeoDetail& detail = builder.detail();
    GeoElementMask mask;
    std::vector<double> scales;
    if (!PopForceCommon::selectPoints(detail, common, &mask, &scales, error)) {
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

    popForceApplySelected(builder, ePopForceWritesForce, mask, scales, [&](const PopForcePoint& point, float* force) {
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
} // PopInteract::apply

PopInteract::PopInteract(NodePtr node)
    : PopForceNode(node)
{
}

PopInteract::~PopInteract()
{
}

const NodeSpec*
PopInteract::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PopInteract::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    addCommonKnobs(page, tr("the interaction"));

    const PopInteractParams defaults;
    _radius = geoOpsAddDoubleKnob(this, page, tr("Radius"), kPopInteractParamRadius,
                                  tr("Two particles closer than this push each other apart. With Use Pscale on, it is "
                                     "multiplied by the mean pscale of the two. 0 turns the interaction off."),
                                  1, defaults.radius, 0., 1.);
    _separation = geoOpsAddDoubleKnob(this, page, tr("Separation"), kPopInteractParamSeparation,
                                      tr("The push between two particles at the same place. It falls linearly to 0 as "
                                         "they reach Radius apart. Values large against mass / substep length make the "
                                         "particles jitter: add substeps on ParticleSolverEnd."),
                                      1, defaults.separation, 0., 100.);
    _attraction = geoOpsAddDoubleKnob(this, page, tr("Attraction"), kPopInteractParamAttraction,
                                      tr("The strongest pull between two particles between Radius and Attraction Radius "
                                         "apart, reached halfway across that band. 0 leaves only the push; a negative "
                                         "value pushes in the band instead."),
                                      1, defaults.attraction, 0., 100.);
    _attractionRadius = geoOpsAddDoubleKnob(this, page, tr("Attraction Radius"), kPopInteractParamAttractionRadius,
                                            tr("The outer edge of the attraction band, scaled by pscale as Radius is. At "
                                               "or below Radius there is no band."),
                                            1, defaults.attractionRadius, 0., 1.);
    _usePscale = geoOpsAddBoolKnob(this, page, tr("Use Pscale"), kPopInteractParamUsePscale,
                                   tr("Multiplies Radius and Attraction Radius by the mean pscale of each pair, so larger "
                                      "particles keep farther apart. Particles without pscale count as 1."),
                                   defaults.usePscale);
}

StatusEnum
PopInteract::renderGeometry(const GeoRenderActionArgs& args,
                            GeoDetailConstPtr* outputDetail,
                            std::string* errorMessage)
{
    using GeoAttribOps::valueAt;

    const PopForceCommonParams common = readCommonParams(args.time, args.view);
    PopInteractParams p;
    p.radius = valueAt<KnobDouble, double>(_radius, p.radius, args.time, args.view);
    p.separation = valueAt<KnobDouble, double>(_separation, p.separation, args.time, args.view);
    p.attraction = valueAt<KnobDouble, double>(_attraction, p.attraction, args.time, args.view);
    p.attractionRadius = valueAt<KnobDouble, double>(_attractionRadius, p.attractionRadius, args.time, args.view);
    p.usePscale = valueAt<KnobBool, bool>(_usePscale, p.usePscale, args.time, args.view);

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

    return renderForce(args, [&](GeoDetailBuilder& builder, PopForceResult* result, std::string* error) { return apply(builder, common, p, result, error, isAborted); }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
