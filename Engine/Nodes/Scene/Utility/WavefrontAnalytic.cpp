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

#include "WavefrontAnalytic.h"

#ifdef NATRON_HAVE_GPU

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <span>
#include <string>

#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuKernel.h"
#include "Engine/Gpu/GpuTexture.h"
#include "Engine/Nodes/Scene/Utility/AnalyticRasterKernels.h"
#include "Engine/Nodes/Scene/Utility/Tracer.h"
#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"

NATRON_NAMESPACE_ENTER

namespace {
// The turn within one span past which a corner's arc strays from the line between its ends: a tenth of a radian
// keeps it within an eighth of a percent of its distance from the axis.
const double kMaxSpanTurn = 0.1;

// The words each tile's overflow buffer holds, and copies to the host: RasterAnalytic.slang's overflow count and
// its near-plane flag.
const std::size_t kFlagWords = 2;

void
splitAddress(std::uint64_t address,
             std::uint32_t& low,
             std::uint32_t& high)
{
    low = static_cast<std::uint32_t>(address & 0xffffffffull);
    high = static_cast<std::uint32_t>(address >> 32);
}

bool
sameCamera(const WavefrontFrame& a,
           const WavefrontFrame& b)
{
    return a.worldToView == b.worldToView && a.projection == b.projection && a.window.x == b.window.x && a.window.y == b.window.y && a.window.width == b.window.width && a.window.height == b.window.height;
}

// The angle between two unit quaternions as rotations, the nearer of q and -q.
double
turnBetween(const PXR_NS::GfVec4d& a,
            const PXR_NS::GfVec4d& b)
{
    const double cosine = std::min(1., std::fabs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]));

    return 2. * std::acos(cosine);
}

WavefrontAnalyticOutcome
failWith(const gpu::GpuStatus& s,
         const std::atomic<bool>& stop,
         gpu::GpuStatus& error)
{
    if (s.aborted || stop.load(std::memory_order_relaxed)) {
        return WavefrontAnalyticOutcome::Stopped;
    }
    error = s;

    return WavefrontAnalyticOutcome::Failed;
}
} // anon namespace

void
WavefrontAnalyticKernels::registerWith(gpu::GpuKernelRegistry& registry)
{
    if (registered) {
        return;
    }
    coverage = registry.registerRaster(analyticCoverageRasterDesc());
    resolve = registry.registerKernel(analyticResolveKernelDesc());
    registered = true;
}

bool
wavefrontAnalyticBins(const std::vector<WavefrontFrame>& passes,
                      std::vector<std::uint32_t>& bins)
{
    const std::size_t n = passes.size();

    bins.clear();
    if (n < 2 || n > kKernelAnalyticMaxBins) {
        return false;
    }

    std::vector<bool> taken(n, false);

    for (std::size_t i = 0; i < n; ++i) {
        const WavefrontFrame& pass = passes[i];

        if (!pass.raster || pass.mapping != WavefrontMapping::Camera || !sameCamera(pass, passes.front())) {
            return false;
        }

        const double at = static_cast<double>(pass.rasterPass.time) * static_cast<double>(n) - 0.5;
        const double bin = std::round(at);

        if (std::fabs(at - bin) > 1e-3 || bin < 0. || bin >= static_cast<double>(n) || taken[static_cast<std::size_t>(bin)]) {
            return false;
        }
        taken[static_cast<std::size_t>(bin)] = true;
        bins.push_back(static_cast<std::uint32_t>(bin));
    }

    return true;
}

std::uint32_t
wavefrontAnalyticSpans(const UtilityScene::Snapshot& snapshot,
                       std::uint32_t bins)
{
    const std::uint32_t segments = static_cast<std::uint32_t>(std::max(snapshot.timeSteps - 1, 1));
    double widest = 0.;

    for (const UtilityScene::Instance& instance : snapshot.instances) {
        for (std::size_t k = 1; k < instance.transformSteps.size(); ++k) {
            widest = std::max(widest, turnBetween(instance.transformSteps[k - 1].rotation, instance.transformSteps[k].rotation));
        }
    }

    const double cuts = std::max(1., std::ceil(widest / kMaxSpanTurn));
    const double spans = static_cast<double>(segments) * cuts;

    return static_cast<std::uint32_t>(std::clamp(spans, 1., static_cast<double>(std::max<std::uint32_t>(bins, 1))));
}

WavefrontAnalyticOutcome
wavefrontBuildAnalyticLists(const WavefrontAnalyticBuild& build,
                            const std::vector<WavefrontFrame>& passes,
                            const std::vector<std::uint32_t>& bins,
                            const std::atomic<bool>& stop,
                            std::shared_ptr<WavefrontAnalyticLists>& out,
                            WavefrontAnalyticStats& stats,
                            gpu::GpuStatus& error)
{
    out.reset();
    if (passes.empty() || bins.size() != passes.size() || build.slotCount == 0) {
        ++stats.framesUnbinned;

        return WavefrontAnalyticOutcome::FallBack;
    }

    gpu::GpuDevice& device = *build.device;
    gpu::GpuBufferPool& pool = *build.pool;
    const WavefrontFrame& frame = passes.front();
    const WavefrontRect& window = frame.window;
    const std::uint32_t binCount = static_cast<std::uint32_t>(passes.size());
    const std::uint32_t slotsPerTexel = build.slotCount;
    std::shared_ptr<WavefrontAnalyticLists> lists = std::make_shared<WavefrontAnalyticLists>();

    lists->shading = build.shading;
    if (lists->shading == WavefrontAnalyticShading::Coarse && binCount <= kWavefrontAnalyticCoarseBins) {
        lists->shading = WavefrontAnalyticShading::EveryBin;
    }
    lists->bins = lists->shading == WavefrontAnalyticShading::Coarse ? kWavefrontAnalyticCoarseBins : binCount;
    lists->buckets = std::clamp<std::uint32_t>(build.buckets, 1, binCount);
    // As many samples as a pixel's plan can need, so that none is ever cut: one for each candidate the resolve can
    // find, the list's slots and the static one, and one for the background; Ends two for each candidate, and
    // Buckets one more for each bucket, its plan halving the buckets of a pixel that sees too many candidates.
    switch (lists->shading) {
    case WavefrontAnalyticShading::Middle:
        lists->planSamples = std::min(binCount, slotsPerTexel + 2);
        break;
    case WavefrontAnalyticShading::Ends:
        lists->planSamples = std::min(binCount, 2 * slotsPerTexel + 3);
        break;
    case WavefrontAnalyticShading::Buckets:
        lists->planSamples = std::min(binCount, lists->buckets + slotsPerTexel + 2);
        break;
    default:
        lists->planSamples = 0;
        break;
    }
    lists->shadingPasses = lists->planSamples > 0 ? lists->planSamples : lists->bins;

    const std::uint32_t spans = std::clamp<std::uint32_t>(build.spans, 1, lists->bins);

    if (window.width <= 0 || window.height <= 0) {
        ++stats.framesUnbinned;

        return WavefrontAnalyticOutcome::FallBack;
    }
    if (gpu::GpuStatus s = build.tracer->rasterScene(lists->scene); !s) {
        return failWith(s, stop, error);
    }

    const GpuTracer::RasterScene& scene = *lists->scene;

    for (const GpuTracer::RasterGeometry& geometry : scene.geometries) {
        if (6ull * geometry.triangleCount * spans > std::numeric_limits<std::uint32_t>::max()) {
            ++stats.framesOverVertices;

            return WavefrontAnalyticOutcome::FallBack;
        }
    }

    std::unique_ptr<gpu::GpuRecordContext> ctx;

    if (gpu::GpuStatus s = gpu::GpuRecordContext::createRaster(*build.registry, ctx, &pool, build.pipelines); !s) {
        return failWith(s, stop, error);
    }
    ctx->setAbortCheck([&stop]() {
        return stop.load(std::memory_order_relaxed);
    });
    if (build.timestamps != VK_NULL_HANDLE) {
        if (device.info().hostQueryReset) {
            vkResetQueryPool(device.device(), build.timestamps, build.firstTimestamp, 2);
        } else {
            ctx->resetQueries(build.timestamps, build.firstTimestamp, 2);
        }
        ctx->writeTimestamp(build.timestamps, build.firstTimestamp);
    }

    const std::uint64_t texels = static_cast<std::uint64_t>(window.width) * static_cast<std::uint64_t>(window.height);
    const std::uint64_t budget = pool.budget();
    const std::uint64_t live = pool.stats().liveBytes;
    // Half the free memory, as batchRaysFor() takes: the passes' own batches need the rest.
    const std::uint64_t spare = budget > live ? (budget - live) / 2 : 0;
    const std::uint64_t jitterBytesPerTexel = 2ull * sizeof(std::uint32_t);
    const std::uint64_t fixedBytesPerTexel = sizeof(std::uint32_t) + 4ull * slotsPerTexel * sizeof(std::uint32_t) + 2ull * lists->planSamples * sizeof(std::uint32_t);
    const std::uint32_t mostJitters = std::min(lists->bins, kKernelAnalyticMaxJitters);
    std::uint32_t jitters = build.jitters > 0 ? std::min(build.jitters, mostJitters) : mostJitters;
    // A frame with cutouts draws no statics, so a single empty one stands in for every jitter's.
    std::uint32_t staticJitters = build.cutouts ? 1 : jitters;

    if (texels * (fixedBytesPerTexel + staticJitters * jitterBytesPerTexel) > spare) {
        const std::uint64_t perTexel = spare / texels;
        const std::uint64_t fit = perTexel > fixedBytesPerTexel ? (perTexel - fixedBytesPerTexel) / jitterBytesPerTexel : 0;

        if (build.cutouts || fit == 0) {
            ++stats.framesOverBudget;

            return WavefrontAnalyticOutcome::FallBack;
        }
        jitters = static_cast<std::uint32_t>(std::min<std::uint64_t>(jitters, fit));
        staticJitters = jitters;
    }

    // The keys, the masks, the statics and the plan are each bound whole, so the largest of them must bind.
    const std::uint64_t bindable = std::min(ctx->maxScratchBytes(), ctx->maxStorageBufferBytes());
    const std::uint64_t widestPerTexel = static_cast<std::uint64_t>(std::max({ slotsPerTexel, staticJitters, lists->planSamples })) * 2 * sizeof(std::uint32_t);
    std::uint64_t side = std::max<std::uint32_t>(device.info().maxImageDimension2D, 1);

    if (build.tileLimit > 0) {
        side = std::min<std::uint64_t>(side, build.tileLimit);
    }
    if (build.tileSide > 0) {
        side = std::min<std::uint64_t>(side, build.tileSide);
    }
    side = std::min(side, static_cast<std::uint64_t>(std::floor(std::sqrt(static_cast<double>(bindable / widestPerTexel)))));
    if (side == 0) {
        ++stats.framesOverBudget;

        return WavefrontAnalyticOutcome::FallBack;
    }

    std::vector<std::uint32_t> passOfBin(binCount, 0);

    for (std::uint32_t i = 0; i < binCount; ++i) {
        passOfBin[bins[i]] = i;
    }

    KernelAnalyticFrame analyticFrame {};
    const KernelRayGenParams rayGen = makeRayGenParams(frame, window);
    const KernelShadeParams shade = makeShadeParams(frame, 1);
    float pad = 1.f;

    std::copy(std::begin(rayGen.nearAtCentre), std::end(rayGen.nearAtCentre), analyticFrame.nearAtCentre);
    std::copy(std::begin(rayGen.nearPerX), std::end(rayGen.nearPerX), analyticFrame.nearPerX);
    std::copy(std::begin(rayGen.nearPerY), std::end(rayGen.nearPerY), analyticFrame.nearPerY);
    std::copy(std::begin(rayGen.farAtCentre), std::end(rayGen.farAtCentre), analyticFrame.farAtCentre);
    std::copy(std::begin(rayGen.farPerX), std::end(rayGen.farPerX), analyticFrame.farPerX);
    std::copy(std::begin(rayGen.farPerY), std::end(rayGen.farPerY), analyticFrame.farPerY);
    analyticFrame.bins = lists->bins;
    analyticFrame.slotCount = slotsPerTexel;
    analyticFrame.windowWidth = window.width;
    analyticFrame.windowHeight = window.height;
    analyticFrame.jitterCount = jitters;
    analyticFrame.staticJitters = staticJitters;
    // The passes' jitters are a low-discrepancy sequence, so the first passes' spread over the pixel evenly. A bin
    // takes the jitter of its own pass, when there are as many as bins, so that the lists see what the passes would.
    for (std::uint32_t j = 0; j < jitters; ++j) {
        const WavefrontRasterPass& pass = passes[j].rasterPass;

        analyticFrame.jitters[j][0] = pass.jitter[0];
        analyticFrame.jitters[j][1] = pass.jitter[1];
        analyticFrame.jitterWeights[j] = pass.weight;
        pad = std::max({ pad, 1.f + std::fabs(pass.jitter[0]), 1.f + std::fabs(pass.jitter[1]) });
    }

    std::vector<std::uint32_t> binJitter(lists->bins, 0);

    for (std::uint32_t b = 0; b < lists->bins; ++b) {
        binJitter[b] = (lists->shading == WavefrontAnalyticShading::Coarse ? b : passOfBin[b]) % jitters;
    }
    setAnalyticBinJitters(analyticFrame, binJitter.data(), lists->bins);
    for (std::uint32_t i = 0; i < binCount; ++i) {
        analyticFrame.passBins[i / 4] |= bins[i] << (8 * (i % 4));
    }
    lists->passBins = bins;
    lists->jitters = jitters;
    lists->tileSide = static_cast<std::uint32_t>(side);
    lists->cutouts = build.cutouts;
    lists->footprint[0] = shade.pixelFootprint[0];
    lists->footprint[1] = shade.pixelFootprint[1];
    lists->hitTables = scene.hitTables ? scene.hitTables->deviceAddress(device) : 0;
    if (gpu::GpuStatus s = pool.acquire(sizeof(analyticFrame), lists->frame); !s) {
        return failWith(s, stop, error);
    }
    if (gpu::GpuStatus s = ctx->updateBuffer(lists->frame.buffer(), 0, std::as_bytes(std::span(&analyticFrame, 1))); !s) {
        return failWith(s, stop, error);
    }

    const int step = static_cast<int>(std::min<std::uint64_t>(side, static_cast<std::uint64_t>(std::numeric_limits<int>::max())));

    for (int tileY = 0; tileY < window.height; tileY += step) {
        for (int tileX = 0; tileX < window.width; tileX += step) {
            WavefrontAnalyticTile tile;

            tile.rect.x = tileX;
            tile.rect.y = tileY;
            tile.rect.width = std::min(step, window.width - tileX);
            tile.rect.height = std::min(step, window.height - tileY);
            lists->tiles.push_back(std::move(tile));
        }
    }

    gpu::GpuBuffer flags;

    if (gpu::GpuStatus s = gpu::GpuBuffer::createStaging(device, std::max<std::size_t>(lists->tiles.size() * kFlagWords * sizeof(std::uint32_t), 16), gpu::kGpuBufferDefaultUsage, flags); !s) {
        return failWith(s, stop, error);
    }

    const PXR_NS::GfMatrix4d viewProjection = frame.worldToView * frame.projection;
    const VkDeviceAddress instances = scene.instances ? scene.instances->deviceAddress(device) : 0;
    std::unique_ptr<gpu::GpuTexture> colour;
    std::unique_ptr<gpu::GpuTexture> depth;

    for (std::size_t t = 0; t < lists->tiles.size(); ++t) {
        WavefrontAnalyticTile& tile = lists->tiles[t];
        const std::uint32_t width = static_cast<std::uint32_t>(tile.rect.width);
        const std::uint32_t height = static_cast<std::uint32_t>(tile.rect.height);
        const std::uint64_t tileTexels = static_cast<std::uint64_t>(width) * height;
        const std::uint64_t slotBytes = tileTexels * slotsPerTexel * 2 * sizeof(std::uint32_t);
        const std::uint64_t jitterBytes = tileTexels * 2 * sizeof(std::uint32_t);

        if (stop.load(std::memory_order_relaxed)) {
            return WavefrontAnalyticOutcome::Stopped;
        }
        if (!colour || colour->desc().width != width || colour->desc().height != height) {
            // The tiles before this one drew into the attachments the context has recorded so far.
            if (colour) {
                ctx->hold(std::shared_ptr<gpu::GpuTexture>(std::move(colour)));
            }
            if (depth) {
                ctx->hold(std::shared_ptr<gpu::GpuTexture>(std::move(depth)));
            }
            colour.reset();
            depth.reset();
            if (gpu::GpuStatus s = gpu::GpuTexture::createAttachment(device, width, height, VK_FORMAT_R32G32_UINT, colour); !s) {
                return failWith(s, stop, error);
            }
            if (gpu::GpuStatus s = gpu::GpuTexture::createDepthAttachment(device, width, height, depth); !s) {
                return failWith(s, stop, error);
            }
        }
        if (gpu::GpuStatus s = pool.acquire(tileTexels * sizeof(std::uint32_t), tile.counts); !s) {
            return failWith(s, stop, error);
        }
        if (gpu::GpuStatus s = pool.acquire(slotBytes, tile.keys); !s) {
            return failWith(s, stop, error);
        }
        if (gpu::GpuStatus s = pool.acquire(slotBytes, tile.masks); !s) {
            return failWith(s, stop, error);
        }
        if (gpu::GpuStatus s = pool.acquire(staticJitters * jitterBytes, tile.statics); !s) {
            return failWith(s, stop, error);
        }
        if (lists->planSamples > 0) {
            if (gpu::GpuStatus s = pool.acquire(tileTexels * lists->planSamples * 2 * sizeof(std::uint32_t), tile.plan); !s) {
                return failWith(s, stop, error);
            }
        }

        gpu::GpuBuffer* overflow = nullptr;

        if (gpu::GpuStatus s = ctx->scratch(kFlagWords * sizeof(std::uint32_t), overflow); !s) {
            return failWith(s, stop, error);
        }
        struct Fill {
            const gpu::GpuBuffer* buffer;
            std::uint64_t bytes;
            std::uint32_t value;
        };
        const std::array<Fill, 4> fills = { Fill { &tile.counts.buffer(), tileTexels * sizeof(std::uint32_t), 0u },
                                            Fill { &tile.keys.buffer(), slotBytes, Tracer::kNoHit },
                                            Fill { &tile.masks.buffer(), slotBytes, 0u },
                                            Fill { overflow, kFlagWords * sizeof(std::uint32_t), 0u } };

        for (const Fill& fill : fills) {
            if (gpu::GpuStatus s = ctx->fillBuffer(*fill.buffer, fill.bytes, fill.value); !s) {
                return failWith(s, stop, error);
            }
        }

        const PXR_NS::GfMatrix4d tileViewProjection = viewProjection * build.tileClip(tile.rect.x, tile.rect.y, tile.rect.width, tile.rect.height);

        if (build.cutouts) {
            if (gpu::GpuStatus s = ctx->fillBuffer(tile.statics.buffer(), staticJitters * jitterBytes, Tracer::kNoHit); !s) {
                return failWith(s, stop, error);
            }
        } else {
            for (std::uint32_t j = 0; j < staticJitters; ++j) {
                GpuTracer::VisibilityPass pass;
                gpu::GpuBuffer* visibility = nullptr;

                for (int r = 0; r < 4; ++r) {
                    for (int c = 0; c < 4; ++c) {
                        pass.viewProjection[r][c] = static_cast<float>(tileViewProjection[r][c]);
                    }
                }
                pass.jitter[0] = analyticFrame.jitters[j][0];
                pass.jitter[1] = analyticFrame.jitters[j][1];
                pass.staticOnly = true;
                if (gpu::GpuStatus s = ctx->scratch(jitterBytes, visibility); !s) {
                    return failWith(s, stop, error);
                }
                if (gpu::GpuStatus s = ctx->beginRasterUint(*colour, { Tracer::kNoHit, Tracer::kNoHit, 0u, 0u }, depth.get(), 1.0f); !s) {
                    return failWith(s, stop, error);
                }
                if (gpu::GpuStatus s = build.tracer->recordVisibility(*ctx, pass); !s) {
                    return failWith(s, stop, error);
                }
                if (gpu::GpuStatus s = ctx->endRaster(); !s) {
                    return failWith(s, stop, error);
                }
                if (gpu::GpuStatus s = ctx->copyToImage(*visibility); !s) {
                    return failWith(s, stop, error);
                }
                if (gpu::GpuStatus s = ctx->copyBuffer(*visibility, 0, tile.statics.buffer(), j * jitterBytes, jitterBytes); !s) {
                    return failWith(s, stop, error);
                }
            }
        }

        KernelAnalyticParams params {};

        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                params.viewProjection[r][c] = static_cast<float>(tileViewProjection[r][c]);
            }
        }
        splitAddress(instances, params.instancesLow, params.instancesHigh);
        splitAddress(lists->hitTables, params.tablesLow, params.tablesHigh);
        params.origin[0] = tile.rect.x;
        params.origin[1] = tile.rect.y;
        params.size[0] = width;
        params.size[1] = height;
        params.spans = spans;
        params.pad = pad;
        params.movingOnly = build.cutouts ? 0u : 1u;
        if (gpu::GpuStatus s = ctx->beginRasterUint(*colour, { Tracer::kNoHit, Tracer::kNoHit, 0u, 0u }); !s) {
            return failWith(s, stop, error);
        }
        for (const GpuTracer::RasterGeometry& geometry : scene.geometries) {
            if (geometry.triangleCount == 0 || geometry.instanceCount == 0) {
                continue;
            }
            params.firstInstance = geometry.firstInstance;
            // The context's abort check runs before each draw, so a stop lands between geometries.
            if (gpu::GpuStatus s = ctx->draw(build.kernels.coverage, gpu::GpuRasterBlend::Replace,
                                             { &lists->frame.buffer(), &tile.counts.buffer(), &tile.keys.buffer(), &tile.masks.buffer(), overflow },
                                             std::as_bytes(std::span(&params, 1)), static_cast<std::uint32_t>(6ull * geometry.triangleCount * spans),
                                             geometry.instanceCount);
                !s) {
                return failWith(s, stop, error);
            }
        }
        if (gpu::GpuStatus s = ctx->endRaster(); !s) {
            return failWith(s, stop, error);
        }
        if (gpu::GpuStatus s = ctx->copyBuffer(*overflow, 0, flags, t * kFlagWords * sizeof(std::uint32_t), kFlagWords * sizeof(std::uint32_t)); !s) {
            return failWith(s, stop, error);
        }
    }
    if (colour) {
        ctx->hold(std::shared_ptr<gpu::GpuTexture>(std::move(colour)));
    }
    if (depth) {
        ctx->hold(std::shared_ptr<gpu::GpuTexture>(std::move(depth)));
    }
    if (build.timestamps != VK_NULL_HANDLE) {
        ctx->writeTimestamp(build.timestamps, build.firstTimestamp + 1);
    }
    if (gpu::GpuStatus s = ctx->submitAndWait(30'000'000'000ull, [&stop]() { return stop.load(std::memory_order_relaxed); }); !s) {
        return failWith(s, stop, error);
    }

    const std::uint32_t* words = static_cast<const std::uint32_t*>(flags.mapped());

    for (std::size_t t = 0; t < lists->tiles.size(); ++t) {
        WavefrontAnalyticTile& tile = lists->tiles[t];

        tile.overflowed = words[kFlagWords * t] != 0;
        tile.nearPlane = words[kFlagWords * t + 1] != 0;
        tile.fallback = tile.overflowed || tile.nearPlane;
        ++stats.tiles;
        stats.overflowTiles += tile.overflowed ? 1 : 0;
        stats.nearPlaneTiles += tile.nearPlane ? 1 : 0;
        if (tile.fallback) {
            ++stats.fallbackTiles;
            tile.counts = gpu::GpuBufferHandle();
            tile.keys = gpu::GpuBufferHandle();
            tile.masks = gpu::GpuBufferHandle();
            tile.statics = gpu::GpuBufferHandle();
            tile.plan = gpu::GpuBufferHandle();
            lists->anyFallback = true;
        }
    }
    stats.jitters = lists->jitters;
    stats.tileSide = lists->tileSide;
    stats.shading = lists->shading;
    stats.slotCount = slotsPerTexel;
    stats.buckets = lists->buckets;
    out = std::move(lists);

    return WavefrontAnalyticOutcome::Built;
}

bool
wavefrontAnalyticPassDraws(const WavefrontAnalyticLists& lists,
                           std::uint32_t pass)
{
    return pass < lists.shadingPasses || lists.anyFallback;
}

gpu::GpuStatus
wavefrontRecordAnalyticHits(gpu::GpuRecordContext& ctx,
                            const WavefrontAnalyticKernels& kernels,
                            const std::shared_ptr<WavefrontAnalyticLists>& lists,
                            const WavefrontFrame& frame,
                            const WavefrontRect& rect,
                            const WavefrontAnalyticTarget& target,
                            const std::atomic<bool>& stop,
                            std::vector<WavefrontRect>& fallback,
                            bool& stopped)
{
    stopped = false;

    const WavefrontRect& window = frame.window;
    const int batchRow = rect.y - window.y;
    const int batchEnd = batchRow + rect.height;
    const gpu::GpuBuffer& frameBuffer = lists->frame.buffer();
    struct Dispatch {
        KernelAnalyticResolveParams params;
        std::array<gpu::GpuBinding, 15> bindings;
        std::uint32_t threads;
    };
    std::vector<Dispatch> dispatches;
    const bool timed = target.timestamps != VK_NULL_HANDLE;

    // Reset even when nothing is dispatched, so that a reader finds the pair unwritten rather than its last use.
    for (const std::uint32_t timestamp : { target.planTimestamp, target.resolveTimestamp }) {
        if (timed && timestamp != kWavefrontAnalyticNoTimestamp) {
            ctx.resetQueries(target.timestamps, timestamp, 2);
        }
    }
    for (const WavefrontAnalyticTile& tile : lists->tiles) {
        const int top = std::max(tile.rect.y, batchRow);
        const int bottom = std::min(tile.rect.y + tile.rect.height, batchEnd);

        if (top >= bottom) {
            continue;
        }

        WavefrontRect part;

        part.x = tile.rect.x;
        part.y = top - batchRow;
        part.width = tile.rect.width;
        part.height = bottom - top;
        if (tile.fallback) {
            fallback.push_back(part);
            continue;
        }
        if (stop.load(std::memory_order_relaxed)) {
            stopped = true;

            return {};
        }

        KernelAnalyticResolveParams params {};

        splitAddress(lists->hitTables, params.tablesLow, params.tablesHigh);
        params.count = static_cast<std::uint32_t>(static_cast<std::uint64_t>(rect.width) * rect.height);
        params.sliceStride = 0;
        params.binCount = 1;
        params.batchRow = batchRow;
        params.tileX = part.x;
        params.tileY = part.y;
        params.tileWidth = part.width;
        params.tileHeight = part.height;
        params.firstTexel = static_cast<std::uint32_t>(top - tile.rect.y) * static_cast<std::uint32_t>(tile.rect.width);
        params.listTexels = static_cast<std::uint32_t>(tile.rect.width) * static_cast<std::uint32_t>(tile.rect.height);
        params.cutouts = target.cutouts ? 1u : 0u;
        params.footprint[0] = lists->footprint[0];
        params.footprint[1] = lists->footprint[1];
        params.buckets = lists->buckets;
        params.planSamples = lists->planSamples;
        switch (lists->shading) {
        case WavefrontAnalyticShading::EveryBin:
            params.mode = kKernelResolveBins;
            params.firstBin = target.pass < lists->passBins.size() ? lists->passBins[target.pass] : lists->bins;
            break;
        case WavefrontAnalyticShading::Coarse:
            params.mode = kKernelResolveBins;
            params.firstBin = target.pass;
            break;
        case WavefrontAnalyticShading::Middle:
        case WavefrontAnalyticShading::Ends:
        case WavefrontAnalyticShading::Buckets:
            params.mode = kKernelResolveSamples;
            params.shading = lists->shading == WavefrontAnalyticShading::Middle ? kKernelShadeMiddle
                : lists->shading == WavefrontAnalyticShading::Ends              ? kKernelShadeEnds
                                                                                : kKernelShadeBuckets;
            params.planSample = target.pass;
            break;
        }

        // Without cutouts the kernel reads none of the cutout tables, nor without a plan the plan, and any buffer
        // stands in for them.
        const auto cutoutTable = [&target, &frameBuffer](std::size_t i) -> const gpu::GpuBuffer& {
            return (target.cutouts && target.cutoutTables[i]) ? *target.cutoutTables[i] : frameBuffer;
        };
        const gpu::GpuBuffer& plan = tile.plan ? tile.plan.buffer() : frameBuffer;
        const std::array<gpu::GpuBinding, 15> bindings = {
            gpu::GpuBinding::storage(0, frameBuffer), gpu::GpuBinding::storage(1, tile.counts.buffer()),
            gpu::GpuBinding::storage(2, tile.keys.buffer()), gpu::GpuBinding::storage(3, tile.masks.buffer()),
            gpu::GpuBinding::storage(4, *target.rays), gpu::GpuBinding::storage(5, *target.weights),
            gpu::GpuBinding::storage(6, *target.hitValues), gpu::GpuBinding::storage(7, *target.hitIds),
            gpu::GpuBinding::storage(8, tile.statics.buffer()), gpu::GpuBinding::storage(9, cutoutTable(0)),
            gpu::GpuBinding::storage(10, cutoutTable(1)), gpu::GpuBinding::storage(11, cutoutTable(2)),
            gpu::GpuBinding::storage(12, cutoutTable(3)), gpu::GpuBinding::storage(13, cutoutTable(4)),
            gpu::GpuBinding::storage(14, plan)
        };
        dispatches.push_back(Dispatch { params, bindings, static_cast<std::uint32_t>(part.width) * static_cast<std::uint32_t>(part.height) });
    }
    if (dispatches.empty()) {
        return {};
    }

    const auto dispatchAll = [&](std::uint32_t mode, std::uint32_t timestamp) -> gpu::GpuStatus {
        if (timed && timestamp != kWavefrontAnalyticNoTimestamp) {
            ctx.writeTimestamp(target.timestamps, timestamp);
        }
        for (const Dispatch& dispatch : dispatches) {
            KernelAnalyticResolveParams params = dispatch.params;

            params.mode = mode;
            if (gpu::GpuStatus s = ctx.dispatchBindings(kernels.resolve, dispatch.bindings, std::as_bytes(std::span(&params, 1)), { dispatch.threads, 1, 1 }); !s) {
                stopped = s.aborted || stop.load(std::memory_order_relaxed);

                return s;
            }
        }
        if (timed && timestamp != kWavefrontAnalyticNoTimestamp) {
            ctx.writeTimestamp(target.timestamps, timestamp + 1);
        }

        return {};
    };

    // The first pass plans every pixel's samples, which the later passes, recorded after it on the same queue, read.
    if (dispatches.front().params.mode == kKernelResolveSamples && target.pass == 0) {
        const utilityProfile::Scope timed(utilityProfile::Stage::AnalyticPlan);

        if (gpu::GpuStatus s = dispatchAll(kKernelResolvePlan, target.planTimestamp); !s) {
            return s;
        }
        ctx.computeBarrier();
    }
    {
        const utilityProfile::Scope timed(utilityProfile::Stage::AnalyticResolve);

        if (gpu::GpuStatus s = dispatchAll(dispatches.front().params.mode, target.resolveTimestamp); !s) {
            return s;
        }
    }
    ctx.hold(lists);

    return {};
}

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU
