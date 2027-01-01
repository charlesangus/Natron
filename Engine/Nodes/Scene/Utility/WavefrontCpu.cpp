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

#include "WavefrontCpu.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <functional>
#include <iterator>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Scene/FogBoxPrimvars.h"
#include "Engine/Nodes/Scene/Utility/EmbreeTracer.h"
#include "Engine/Nodes/Scene/Utility/UtilityLight.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/Nodes/Scene/Utility/UtilityVolumeShadow.h"
#include "Engine/PoolParallelFor.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
const int kTileSize = 64;
// Lights sampled per shading pass, which bounds a tile's shadow buffers to 16 rays per pixel.
const std::uint32_t kLightBatch = 16;

std::vector<WavefrontRect>
splitIntoTiles(const WavefrontRect& window)
{
    std::vector<WavefrontRect> tiles;

    for (int y = 0; y < window.height; y += kTileSize) {
        for (int x = 0; x < window.width; x += kTileSize) {
            WavefrontRect tile;

            tile.x = window.x + x;
            tile.y = window.y + y;
            tile.width = std::min(kTileSize, window.width - x);
            tile.height = std::min(kTileSize, window.height - y);
            tiles.push_back(tile);
        }
    }

    return tiles;
}

Tracer::RayBatch
rayBatchOf(const float* rays,
           std::size_t count)
{
    Tracer::RayBatch batch;

    batch.originX = rays;
    batch.originY = rays + count;
    batch.originZ = rays + 2 * count;
    batch.directionX = rays + 3 * count;
    batch.directionY = rays + 4 * count;
    batch.directionZ = rays + 5 * count;
    batch.tMin = rays + 6 * count;
    batch.tMax = rays + 7 * count;
    batch.time = rays + 8 * count;
    batch.fromInstance = rays + 9 * count;
    batch.fromPrimitive = rays + 10 * count;
    batch.count = count;

    return batch;
}

Tracer::HitBatch
hitBatchOf(float* surface,
           std::uint32_t* ids,
           std::size_t count)
{
    Tracer::HitBatch hits;

    hits.t = surface;
    hits.u = surface + count;
    hits.v = surface + 2 * count;
    hits.geometry = ids;
    hits.instance = ids + count;
    hits.primitive = ids + 2 * count;

    return hits;
}

/**
 * @brief Takes count rays' hits on to the surfaces the rays really meet, tracing again from past each
 * hole up to maxCutouts times. Only the rays still going on are traced again, gathered into a
 * batch of their own. Returns false when stop ended it.
 **/
bool
resolveHits(const Tracer& tracer,
            const KernelShadeBuffers& tables,
            KernelResolveParams params,
            KernelResolveBuffers buffers,
            std::size_t count,
            std::uint32_t maxCutouts,
            const std::atomic<bool>& stop)
{
    std::vector<float> retrace(count * kKernelRayArrays);
    std::vector<float> nextSurface(count * 3);
    std::vector<std::uint32_t> nextIds(count * 3);
    std::vector<std::size_t> pending;
    std::vector<float> gathered;
    std::vector<float> gatheredSurface;
    std::vector<std::uint32_t> gatheredIds;
    const std::uint32_t flags = params.flags;

    buffers.nextHitSurface = nextSurface.data();
    buffers.nextHitIds = nextIds.data();
    buffers.retrace = retrace.data();
    params.count = static_cast<std::uint32_t>(count);
    for (std::uint32_t pass = 0;; ++pass) {
        params.flags = flags | (pass > 0 ? kKernelResolveMerge : 0u) | (pass == maxCutouts ? kKernelResolveLast : 0u);
        runResolveHitsKernel(params, tables, buffers);
        if (pass == maxCutouts) {
            return true;
        }

        const float* tMax = retrace.data() + 7 * count;

        pending.clear();
        for (std::size_t ray = 0; ray < count; ++ray) {
            if (tMax[ray] >= 0.f) {
                pending.push_back(ray);
            }
        }
        if (pending.empty()) {
            return true;
        }
        if (stop.load(std::memory_order_relaxed)) {
            return false;
        }

        const std::size_t n = pending.size();

        gathered.resize(n * kKernelRayArrays);
        gatheredSurface.resize(n * 3);
        gatheredIds.resize(n * 3);
        for (std::size_t a = 0; a < kKernelRayArrays; ++a) {
            for (std::size_t i = 0; i < n; ++i) {
                gathered[a * n + i] = retrace[a * count + pending[i]];
            }
        }
        tracer.intersect(rayBatchOf(gathered.data(), n), hitBatchOf(gatheredSurface.data(), gatheredIds.data(), n));
        for (std::size_t a = 0; a < 3; ++a) {
            for (std::size_t i = 0; i < n; ++i) {
                nextSurface[a * count + pending[i]] = gatheredSurface[a * n + i];
                nextIds[a * count + pending[i]] = gatheredIds[a * n + i];
            }
        }
    }
}

/**
 * @brief Draws the Pixel points of bins into the hits of a tile's camera rays; with additiveColor, four floats a ray,
 * leaves the hits alone and writes there what the points in front of them add. With pixelFootprint, as
 * KernelResolveParams has it, points are not drawn where their materials leave holes.
 **/
void
drawPointPixels(const WavefrontPointPixels& bins,
                const WavefrontRect& rect,
                const KernelShadeBuffers& tables,
                const float* rays,
                float* hitSurface,
                std::uint32_t* hitIds,
                float* additiveColor,
                const float* pixelFootprint)
{
    KernelPointPixelsParams params {
        { static_cast<std::uint32_t>(rect.width) * static_cast<std::uint32_t>(rect.height), bins.steps,
          (additiveColor ? kKernelPointPixelsAdditive : 0u) | (pixelFootprint ? kKernelPointPixelsHoles : 0u), bins.cellShift },
        { bins.window.x, bins.window.y, bins.window.width, bins.window.height },
        { rect.x, rect.y, rect.width, rect.height },
        { 0.f, 0.f, 0.f, 0.f },
    };

    if (pixelFootprint) {
        std::copy_n(pixelFootprint, 4, params.pixelFootprint);
    }

    KernelPointPixelsBuffers buffers;

    buffers.rays = rays;
    buffers.hitSurface = hitSurface;
    buffers.hitIds = hitIds;
    buffers.candidates = bins.candidates.data();
    buffers.candidateCount = bins.candidates.size() / 4;
    buffers.screens = bins.screens.data();
    buffers.screenCount = bins.screens.size() / 2;
    buffers.pixelOffsets = bins.pixelOffsets.data();
    buffers.pixelOffsetCount = bins.pixelOffsets.size();
    buffers.pixelCandidates = bins.pixelCandidates.data();
    buffers.pixelCandidateCount = bins.pixelCandidates.size();
    buffers.additiveColor = additiveColor;
    runPointPixelsKernel(params, tables, buffers);
}

/**
 * @brief Adds to color, four floats a ray, the traced additive points between each of count camera rays' starts and
 * the surface it hit at hitT: display colour times opacity, and opacity in alpha. Returns false when stop ended it.
 **/
bool
sumTracedPoints(const Tracer& tracer,
                const KernelShadeBuffers& tables,
                const Tracer::RayBatch& rays,
                const float* hitT,
                const std::atomic<bool>& stop,
                std::vector<float>& color)
{
    // Rays between polls of stop; a ray through a dense cloud meets any number of points.
    const std::size_t batchSize = 64;
    std::vector<float> tMax(rays.count);

    for (std::size_t ray = 0; ray < rays.count; ++ray) {
        tMax[ray] = std::min(rays.tMax[ray], hitT[ray]);
    }
    for (std::size_t first = 0; first < rays.count; first += batchSize) {
        if (stop.load(std::memory_order_relaxed)) {
            return false;
        }

        Tracer::RayBatch batch;

        batch.originX = rays.originX + first;
        batch.originY = rays.originY + first;
        batch.originZ = rays.originZ + first;
        batch.directionX = rays.directionX + first;
        batch.directionY = rays.directionY + first;
        batch.directionZ = rays.directionZ + first;
        batch.tMin = rays.tMin + first;
        batch.tMax = tMax.data() + first;
        batch.time = rays.time + first;
        batch.count = std::min(batchSize, rays.count - first);
        tracer.accumulatePoints(batch, [&](std::size_t ray, std::uint32_t geometry, std::uint32_t /*instance*/, std::uint32_t point, float t) {
            // As the Pixel points' kernel has it, the surface wins a tie.
            if (geometry >= tables.geometryCount || !(t < hitT[first + ray])) {
                return;
            }

            const KernelGeometryRecord& record = tables.geometries[geometry];
            const bool constant = (record.colorBinding & kKernelColorBindingMask) == static_cast<std::uint32_t>(UtilityScene::eColorBindingConstant);
            const float* source = tables.colors + 4 * (static_cast<std::size_t>(record.colorOffset) + (constant ? 0 : point));
            float* sum = color.data() + 4 * (first + ray);

            for (int c = 0; c < 3; ++c) {
                sum[c] += source[c] * source[3];
            }
            sum[3] += source[3];
        });
    }

    return true;
}

struct TileVolumes {
    const std::vector<UtilityVolumeSource>* sources = nullptr;
    UtilityVolumeLights lights {};
};

// windowDepth() in Kernels/ShadeHit.slang, for a point alongRay of the way to the ray's far end.
float
wavefrontWindowDepth(const KernelShadeParams& params,
                     float alongRay)
{
    const float viewZ = params.viewZAtNear + alongRay * (params.viewZAtFar - params.viewZAtNear);
    const float clipZ = params.projection[0] * viewZ + params.projection[1];
    const float clipW = params.projection[2] * viewZ + params.projection[3];

    return 0.5f * clipZ / clipW + 0.5f;
}

/**
 * @brief Marches the tile's camera rays through the volumes in front of their hits, a row at a time, leaving in
 * volumeColor the premultiplied light and opacity they add and in volumeTransmittance what they let through from
 * behind, and in crossings, when given, the sample past which each ray's volumes are more opaque than not. Shadow
 * rays go through the same occlusion path as the surfaces'. segments, when given, takes the stretches the light and
 * opacity came from. volumeTransmittanceRgb, when given, takes the per-channel transmittance that volumes with an
 * absorption colour leave, where volumeTransmittance holds its mean. Returns false when stop ended it.
 **/
bool
marchTileVolumes(const WavefrontFrame& frame,
                 const WavefrontRect& rect,
                 const Tracer& tracer,
                 const WavefrontShadeTables& tables,
                 const TileVolumes& volumes,
                 const float* rays,
                 const float* hitT,
                 std::uint32_t seed,
                 const std::atomic<bool>& stop,
                 std::uint64_t& shadowRaysTraced,
                 std::vector<float>* volumeColor,
                 std::vector<float>* volumeTransmittance,
                 const UtilityVolumeCrossings* crossings,
                 const UtilityVolumeSegments* segments,
                 std::vector<float>* volumeTransmittanceRgb)
{
    const std::size_t count = static_cast<std::size_t>(rect.width) * rect.height;
    const KernelShadeBuffers tableBuffers = tables.buffers();
    const bool resolveShadows = tables.hasHoles() || tables.hasTransmission();
    std::vector<std::uint32_t> pixelKeys(count);
    std::vector<float> shadowSurface;
    std::vector<std::uint32_t> shadowIds;
    std::vector<std::uint32_t> blockedWords;
    std::vector<std::uint8_t> blocked;
    KernelResolveParams resolveParams {};

    resolveParams.linkWords = tables.linkWords();
    if (tables.hasHoles()) {
        const KernelShadeParams params = makeShadeParams(frame, static_cast<std::uint32_t>(count));

        std::copy(std::begin(params.pixelFootprint), std::end(params.pixelFootprint), std::begin(resolveParams.pixelFootprint));
    }
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t pixelX = static_cast<std::uint32_t>(rect.x) + static_cast<std::uint32_t>(i % static_cast<std::size_t>(rect.width));
        const std::uint32_t pixelY = static_cast<std::uint32_t>(rect.y) + static_cast<std::uint32_t>(i / static_cast<std::size_t>(rect.width));

        pixelKeys[i] = (pixelY << 16) ^ pixelX;
    }

    const UtilityVolumeShadowTracer traceShadows = [&](float* shadowRays, const std::uint32_t* lights, float* contributions, std::size_t n) -> bool {
        const OcclusionFilter filter = tables.occlusionFilter(lights);
        const Tracer::RayBatch batch = rayBatchOf(shadowRays, n);

        shadowRaysTraced += n;
        blockedWords.assign(n, 0u);
        if (resolveShadows) {
            KernelResolveParams shadowParams = resolveParams;
            KernelResolveBuffers shadowBuffers;

            shadowSurface.resize(n * 3);
            shadowIds.resize(n * 3);
            shadowParams.flags = kKernelResolveShadow | (filter.casterMasks ? kKernelResolveShadowLinked : 0u);
            shadowBuffers.rays = shadowRays;
            shadowBuffers.hitSurface = shadowSurface.data();
            shadowBuffers.hitIds = shadowIds.data();
            shadowBuffers.blocked = blockedWords.data();
            shadowBuffers.rayLights = lights;
            shadowBuffers.shadowContributions = contributions;
            tracer.intersect(batch, hitBatchOf(shadowSurface.data(), shadowIds.data(), n));
            if (!resolveHits(tracer, tableBuffers, shadowParams, shadowBuffers, n, frame.maxCutouts, stop)) {
                return false;
            }
        } else {
            blocked.assign(n, 0u);
            tracer.occluded(batch, blocked.data(), filter.casterMasks ? &filter : nullptr);
            std::copy(blocked.begin(), blocked.end(), blockedWords.begin());
        }
        for (std::size_t i = 0; i < n; ++i) {
            if (blockedWords[i] != 0u) {
                std::fill_n(contributions + 4 * i, 4, 0.f);
            }
        }

        return true;
    };

    UtilityVolumeMarchParams params;

    params.stepRate = frame.volumeStepRate;
    params.seed = seed;
    params.domeAmbient = frame.volumeDomeAmbient;

    UtilityVolumeRays marched;

    marched.arrays = rays;
    marched.stride = count;
    marched.count = static_cast<std::size_t>(rect.width);
    marched.far = hitT;
    marched.pixelKeys = pixelKeys.data();
    volumeColor->assign(count * 4, 0.f);
    volumeTransmittance->assign(count, 1.f);
    if (volumeTransmittanceRgb) {
        volumeTransmittanceRgb->assign(count * 3, 1.f);
    }
    for (int row = 0; row < rect.height; ++row) {
        if (stop.load(std::memory_order_relaxed)) {
            return false;
        }
        marched.first = static_cast<std::size_t>(row) * static_cast<std::size_t>(rect.width);
        if (!utilityVolumeMarch(*volumes.sources, volumes.lights, params, marched, traceShadows, stop, volumeColor->data(), volumeTransmittance->data(),
                                nullptr, crossings, segments, volumeTransmittanceRgb ? volumeTransmittanceRgb->data() : nullptr)) {
            return false;
        }
    }

    return true;
}

// A tile stop ends early never reaches the film. Returns the deepest bounce any of its rays took, and adds the shadow
// rays it traced to shadowRaysTraced.
std::uint32_t
renderTile(const WavefrontFrame& frame,
           const WavefrontRect& rect,
           const Tracer& tracer,
           const WavefrontShadeTables& tables,
           bool drawsPoints,
           const TileVolumes& volumes,
           WavefrontFilm& film,
           const std::atomic<bool>& stop,
           std::uint64_t& shadowRaysTraced)
{
    const std::size_t count = static_cast<std::size_t>(rect.width) * rect.height;
    std::vector<float> rays(count * kKernelRayArrays);
    std::vector<float> weights(count);
    std::vector<float> hitSurface(count * 3);
    std::vector<std::uint32_t> hitIds(count * 3);
    std::vector<float> color(count * 4);
    std::vector<float> depth(count);
    std::vector<std::int32_t> primId(count);
    std::vector<std::int32_t> instanceId(count);

    const Tracer::HitBatch hits = hitBatchOf(hitSurface.data(), hitIds.data(), count);

    if (frame.mapping == WavefrontMapping::UvUnwrap) {
        const WavefrontUnwrap& unwrap = *frame.unwrap;

        runRayGenUvKernel(makeRayGenParams(frame, rect), unwrap.grid.data(), unwrap.triangles.data(), rays.data(), hitSurface.data(), hitIds.data(), weights.data());
    } else {
        runRayGenKernel(makeRayGenParams(frame, rect), rays.data(), weights.data(), frame.cameraSteps.data(), frame.cameraSteps.size() / 4);
        tracer.intersect(rayBatchOf(rays.data(), count), hits);
    }

    const KernelShadeBuffers tableBuffers = tables.buffers();

    const bool additive = frame.pointBlend == WavefrontPointBlend::Additive;

    KernelShadeBuffers buffers = tableBuffers;
    KernelShadeParams params = makeShadeParams(frame, static_cast<std::uint32_t>(count));
    const bool holes = tables.hasHoles();
    const bool transmission = tables.hasTransmission();
    // Shadow rays then take closest hits, so that a hole or a transmissive surface lets them go on.
    const bool resolveShadows = holes || transmission;
    const WavefrontDeepBins* deepBins = film.deepBins();
    const WavefrontAovs wanted = film.aovs();
    const bool deep = wanted.has(UtilityAov::Deep) && deepBins && deepBins->data && deepBins->width > 0 && deepBins->height > 0 && deepBins->slotCount > 0
        && deepBins->aovFloats == wavefrontDeepAovFloats(wanted);
    // Opacity is all the camera rays find, so no light is sampled and no path bounces.
    const bool opacityOnly = deep && deepBins->opacityOnly();
    // The ids are not in aovOut's AOVs, so a deep frame that carries them has the shading write them after its planes.
    const bool deepIds = deep && (wanted.has(UtilityAov::PrimId) || wanted.has(UtilityAov::InstanceId));
    // A deep camera ray goes on through every surface that lets it, whatever the frame's transmission.
    const std::uint32_t limit = wavefrontBounceLimit(frame, transmission || deep);
    KernelResolveParams resolveParams {};

    resolveParams.linkWords = tables.linkWords();
    if (holes) {
        std::copy(std::begin(params.pixelFootprint), std::end(params.pixelFootprint), std::begin(resolveParams.pixelFootprint));

        KernelResolveBuffers primary;

        primary.rays = rays.data();
        primary.hitSurface = hitSurface.data();
        primary.hitIds = hitIds.data();
        if (!resolveHits(tracer, tableBuffers, resolveParams, primary, count, frame.maxCutouts, stop)) {
            return 0;
        }
    }
    // Only now do the hits tell how far each ray sees past the holes in front of it.
    if (frame.pointPixels && frame.mapping == WavefrontMapping::Camera && !additive) {
        drawPointPixels(*frame.pointPixels, rect, tableBuffers, rays.data(), hitSurface.data(), hitIds.data(), nullptr, holes ? params.pixelFootprint : nullptr);
    }

    std::vector<float> additiveColor;
    // Volumes sit over the surfaces behind them, which the film composites only through its additive colour.
    // A deep frame lays the volumes into its bins as fragments of their own instead.
    const bool marchesVolumes = volumes.sources && !volumes.sources->empty() && frame.mapping != WavefrontMapping::UvUnwrap && (wanted.has(UtilityAov::Color) || deep);
    std::vector<float> volumeColor;
    std::vector<float> volumeTransmittance;
    std::vector<float> volumeTransmittanceRgb;
    const bool absorbs = marchesVolumes
        && std::any_of(volumes.sources->begin(), volumes.sources->end(), [](const UtilityVolumeSource& source) { return utilityVolumeAbsorbs(source.shading); });
    const bool recordsCrossings = marchesVolumes && !deep
        && (wanted.has(UtilityAov::Depth) || wanted.has(UtilityAov::PrimId) || wanted.has(UtilityAov::InstanceId) || wanted.has(UtilityAov::CryptoObject)
            || wanted.has(UtilityAov::CryptoMaterial) || wanted.has(UtilityAov::CryptoAsset));
    std::vector<std::int32_t> crossingSource;
    std::vector<float> crossingT;
    UtilityVolumeCrossings crossings;

    if (recordsCrossings) {
        crossingSource.assign(count, -1);
        crossingT.assign(count, 0.f);
        crossings.source = crossingSource.data();
        crossings.t = crossingT.data();
    }

    std::vector<UtilityVolumeSegment> segmentRecords;
    std::vector<std::uint32_t> segmentCounts;
    UtilityVolumeSegments segments;

    if (marchesVolumes && deep) {
        // Half the Working Samples per volume leaves the rest for the surfaces behind it and for other volumes.
        segments.perSource = std::max<std::uint32_t>(1u, deepBins->slotCount / 2u);
        segments.capacity = static_cast<std::size_t>(segments.perSource) * volumes.sources->size();
        segmentRecords.resize(count * segments.capacity);
        segmentCounts.assign(count, 0u);
        segments.records = segmentRecords.data();
        segments.counts = segmentCounts.data();
    }
    if (marchesVolumes
        && !marchTileVolumes(frame, rect, tracer, tables, volumes, rays.data(), hits.t, params.pixels[3], stop, shadowRaysTraced, &volumeColor, &volumeTransmittance,
                             recordsCrossings ? &crossings : nullptr, (marchesVolumes && deep) ? &segments : nullptr, absorbs ? &volumeTransmittanceRgb : nullptr)) {
        return 0;
    }

    if (additive && drawsPoints && wanted.has(UtilityAov::Color) && !deep && frame.mapping != WavefrontMapping::UvUnwrap) {
        additiveColor.assign(count * 4, 0.f);
        if (frame.pointShape != WavefrontPointShape::Pixel) {
            if (!sumTracedPoints(tracer, tableBuffers, rayBatchOf(rays.data(), count), hits.t, stop, additiveColor)) {
                return 0;
            }
        } else if (frame.pointPixels && frame.mapping == WavefrontMapping::Camera) {
            drawPointPixels(*frame.pointPixels, rect, tableBuffers, rays.data(), hitSurface.data(), hitIds.data(), additiveColor.data(), nullptr);
        }
    }

    buffers.depthOut = depth.data();
    buffers.primIdOut = primId.data();
    buffers.instanceIdOut = instanceId.data();

    const std::uint32_t dataAovs = wavefrontDataAovs(wanted);
    const std::uint32_t lightGroups = wavefrontLightGroupCount(wanted);
    const bool splits = wavefrontSplitsLighting(wanted);
    std::vector<float> aovOut(count * (wavefrontAovFloats(wanted) + (deepIds ? 2 : 0)));
    const std::array<float, kKernelCameraRows * 4> cameraRows = wavefrontCameraRows(frame);
    const std::vector<std::uint32_t> groupPlanes = lightGroups > 0 ? wavefrontLightGroupPlanes(tables, wanted) : std::vector<std::uint32_t>();

    params.aovs = dataAovs;
    params.aovLayout[1] = lightGroups;
    params.deep[2] = deepIds ? 1u : 0u;
    params.aovLayout[2] = groupPlanes.empty() ? kKernelNoLightGroup : groupPlanes.back();
    buffers.aovOut = aovOut.empty() ? nullptr : aovOut.data();
    buffers.cameraRows = cameraRows.data();
    buffers.lightGroupPlanes = groupPlanes.empty() ? nullptr : groupPlanes.data();
    buffers.lightGroupPlaneCount = groupPlanes.size();

    // The rays the paths go on with, as many as the batch last shaded and in its layout.
    std::vector<float> nextRays(limit > 0 ? count * kKernelRayArrays : 0);
    std::vector<KernelPathState> nextPaths(limit > 0 ? count : 0);
    const std::uint32_t lightCount = opacityOnly ? 0u : tables.lightCount();
    const std::uint32_t batch = std::min(lightCount, kLightBatch);
    const std::size_t shadowCapacity = count * batch;
    std::vector<float> shadowRays(shadowCapacity * kKernelRayArrays);
    std::vector<float> contributions(shadowCapacity * 4);
    std::vector<std::uint32_t> shadowLights(shadowCapacity);
    std::vector<std::uint32_t> shadowLobes(splits ? shadowCapacity * kKernelShadowLobeWords : 0);
    std::vector<std::uint8_t> blocked(resolveShadows ? 0 : shadowCapacity);
    std::vector<std::uint32_t> blockedWords(shadowCapacity);
    const OcclusionFilter filter = tables.occlusionFilter(shadowLights.data());
    std::vector<float> shadowSurface(resolveShadows ? shadowCapacity * 3 : 0);
    std::vector<std::uint32_t> shadowIds(resolveShadows ? shadowCapacity * 3 : 0);

    buffers.shadowRays = shadowRays.data();
    buffers.shadowContributions = contributions.data();
    buffers.shadowLights = shadowLights.data();
    buffers.shadowLobes = shadowLobes.empty() ? nullptr : shadowLobes.data();
    params.lighting[1] = batch;
    params.lighting[2] = tables.linkWords();
    params.lighting[3] = lightCount;
    params.pixels[0] = static_cast<std::uint32_t>(rect.x);
    params.pixels[1] = static_cast<std::uint32_t>(rect.y);
    params.pixels[2] = static_cast<std::uint32_t>(rect.width);
    params.bounce[1] = limit;
    params.deep[0] = deep ? 1u : 0u;
    params.deep[1] = opacityOnly ? 1u : 0u;

    // Records the fragments of the n rays just shaded, and marks which of the paths they queued ended in one.
    const auto recordDeep = [&](std::uint32_t bounce, std::size_t n, const float* rayArrays, const float* surface, const std::uint32_t* ids, const float* colorOut, const KernelPathState* paths) {
        KernelDeepBinsParams deepParams {};

        deepParams.count = static_cast<std::uint32_t>(n);
        deepParams.bounce = bounce;
        deepParams.continues = limit > bounce ? 1u : 0u;
        deepParams.tileX = static_cast<std::uint32_t>(rect.x);
        deepParams.tileY = static_cast<std::uint32_t>(rect.y);
        deepParams.tileWidth = static_cast<std::uint32_t>(rect.width);
        deepParams.filmWidth = deepBins->width;
        deepParams.filmHeight = deepBins->height;
        deepParams.slotCount = deepBins->slotCount;
        deepParams.sampleTag = static_cast<std::uint32_t>(std::max(0, frame.sampling.sampleIndex)) + 1u;
        deepParams.mergeDistance = deepBins->mergeDistance;
        deepParams.aovs = dataAovs;
        deepParams.lightGroups = lightGroups;
        deepParams.ids = deepIds ? 1u : 0u;
        deepParams.aovRays = static_cast<std::uint32_t>(count);
        deepParams.binAovs = wavefrontDeepAovs(wanted);
        deepParams.closestAovs = wavefrontDeepClosestAovs(wanted);
        deepParams.binAovFloats = deepBins->aovFloats;
        deepParams.colorFloats = deepBins->colorFloats;
        deepParams.spanFloats = deepBins->spanFloats;
        runDeepBinsKernel(deepParams, rayArrays, surface, ids, colorOut, reinterpret_cast<const std::uint32_t*>(paths), nextRays.data(),
                          reinterpret_cast<std::uint32_t*>(nextPaths.data()), weights.data(), cameraRows.data(), deepBins->data, aovOut.data(), aovOut.size());
    };

    // Records the tile's stretches of volume in the bins, in front of the surfaces bounce 0 records behind them.
    const auto recordVolumeSegments = [&](const UtilityVolumeSegments& marched) {
        const std::size_t records = count * marched.capacity;
        const std::size_t perRecordFloats = wavefrontAovFloats(wanted);
        std::vector<float> spans(records * 2);
        std::vector<float> colors(records * 4);
        std::vector<float> recordAovs(records * (perRecordFloats + (deepIds ? 2 : 0)), 0.f);

        for (std::size_t r = 0; r < records; ++r) {
            const UtilityVolumeSegment& record = marched.records[r];

            spans[2 * r] = record.front;
            spans[2 * r + 1] = record.back;
            std::copy(record.color, record.color + 3, colors.begin() + 4 * r);
            colors[4 * r + 3] = record.alpha;
            if (deepIds && record.source >= 0) {
                const UtilityVolumeSource& source = (*volumes.sources)[static_cast<std::size_t>(record.source)];

                std::memcpy(&recordAovs[perRecordFloats * records + r], &source.primId, sizeof(float));
                std::memcpy(&recordAovs[(perRecordFloats + 1) * records + r], &source.instanceId, sizeof(float));
            }
        }

        KernelDeepBinsParams deepParams {};

        deepParams.count = static_cast<std::uint32_t>(count);
        deepParams.tileX = static_cast<std::uint32_t>(rect.x);
        deepParams.tileY = static_cast<std::uint32_t>(rect.y);
        deepParams.tileWidth = static_cast<std::uint32_t>(rect.width);
        deepParams.filmWidth = deepBins->width;
        deepParams.filmHeight = deepBins->height;
        deepParams.slotCount = deepBins->slotCount;
        deepParams.sampleTag = static_cast<std::uint32_t>(std::max(0, frame.sampling.sampleIndex)) + 1u;
        deepParams.mergeDistance = deepBins->mergeDistance;
        deepParams.aovs = dataAovs;
        deepParams.lightGroups = lightGroups;
        deepParams.ids = deepIds ? 1u : 0u;
        deepParams.aovRays = static_cast<std::uint32_t>(records);
        deepParams.binAovs = wavefrontDeepAovs(wanted);
        deepParams.closestAovs = wavefrontDeepClosestAovs(wanted);
        deepParams.binAovFloats = deepBins->aovFloats;
        deepParams.colorFloats = deepBins->colorFloats;
        deepParams.spanFloats = deepBins->spanFloats;
        deepParams.segments = static_cast<std::uint32_t>(marched.capacity);
        runDeepVolumeSegmentsKernel(deepParams, rays.data(), spans.data(), marched.counts, colors.data(), weights.data(), cameraRows.data(), deepBins->data,
                                    recordAovs.empty() ? nullptr : recordAovs.data(), recordAovs.size());
    };

    // Shades n hits into colorOut, every light batch, and on the first queues each path's next ray.
    const auto shade = [&](KernelShadeParams shadeParams, std::size_t n, float* colorOut) -> bool {
        const std::size_t shadowCount = n * batch;
        std::uint32_t first = 0;

        shadeParams.count = static_cast<std::uint32_t>(n);
        buffers.colorOut = colorOut;
        do {
            if (stop.load(std::memory_order_relaxed)) {
                return false;
            }
            shadeParams.lighting[0] = first;
            runShadeSurfaceKernel(shadeParams, buffers);
            if (batch == 0) {
                break;
            }

            const Tracer::RayBatch shadows = rayBatchOf(shadowRays.data(), shadowCount);

            shadowRaysTraced += shadowCount;

            if (resolveShadows) {
                KernelResolveParams shadowParams = resolveParams;
                KernelResolveBuffers shadowBuffers;

                shadowParams.flags = kKernelResolveShadow | (filter.casterMasks ? kKernelResolveShadowLinked : 0u);
                shadowBuffers.rays = shadowRays.data();
                shadowBuffers.hitSurface = shadowSurface.data();
                shadowBuffers.hitIds = shadowIds.data();
                shadowBuffers.blocked = blockedWords.data();
                shadowBuffers.rayLights = shadowLights.data();
                shadowBuffers.shadowContributions = contributions.data();
                tracer.intersect(shadows, hitBatchOf(shadowSurface.data(), shadowIds.data(), shadowCount));
                if (!resolveHits(tracer, tableBuffers, shadowParams, shadowBuffers, shadowCount, frame.maxCutouts, stop)) {
                    return false;
                }
            } else {
                tracer.occluded(shadows, blocked.data(), filter.casterMasks ? &filter : nullptr);
                std::copy(blocked.begin(), blocked.begin() + static_cast<std::ptrdiff_t>(shadowCount), blockedWords.begin());
            }

            const KernelShadeLightsParams lightsParams { static_cast<std::uint32_t>(n), batch, dataAovs, lightGroups, static_cast<std::uint32_t>(count), { 0u, 0u, 0u } };

            runShadeLightsKernel(lightsParams, colorOut, contributions.data(), blockedWords.data(), buffers.shadowLobes, buffers.aovOut, aovOut.size());
            first += batch;
        } while (first < lightCount);

        return true;
    };

    std::vector<float> bounceRays;
    std::vector<KernelPathState> bouncePaths;
    std::vector<float> bounceSurface;
    std::vector<std::uint32_t> bounceIds;
    std::vector<float> bounceColor;

    buffers.rays = rays.data();
    buffers.hitSurface = hitSurface.data();
    buffers.hitIds = hitIds.data();
    buffers.nextRays = nextRays.data();
    buffers.nextPaths = nextPaths.data();
    if (!shade(params, count, color.data())) {
        return 0;
    }
    if (deep && !segmentRecords.empty()) {
        recordVolumeSegments(segments);
    }
    if (deep) {
        recordDeep(0, count, rays.data(), hitSurface.data(), hitIds.data(), color.data(), nullptr);
    }

    std::uint32_t deepest = 0;
    std::size_t queued = count;

    for (std::uint32_t bounce = 1; bounce <= limit; ++bounce) {
        if (stop.load(std::memory_order_relaxed)) {
            return 0;
        }

        // Only the paths still going on are traced, gathered into a batch of their own.
        const float* tMax = nextRays.data() + 7 * queued;
        std::vector<std::size_t> active;

        for (std::size_t ray = 0; ray < queued; ++ray) {
            if (tMax[ray] >= 0.f) {
                active.push_back(ray);
            }
        }
        if (active.empty()) {
            break;
        }
        deepest = bounce;

        const std::size_t n = active.size();

        bounceRays.resize(n * kKernelRayArrays);
        bouncePaths.resize(n);
        bounceSurface.resize(n * 3);
        bounceIds.resize(n * 3);
        bounceColor.assign(n * 4, 0.f);
        for (std::size_t a = 0; a < kKernelRayArrays; ++a) {
            for (std::size_t i = 0; i < n; ++i) {
                bounceRays[a * n + i] = nextRays[a * queued + active[i]];
            }
        }
        for (std::size_t i = 0; i < n; ++i) {
            bouncePaths[i] = nextPaths[active[i]];
        }
        queued = n;
        tracer.intersect(rayBatchOf(bounceRays.data(), n), hitBatchOf(bounceSurface.data(), bounceIds.data(), n));
        if (holes) {
            KernelResolveParams bounceResolve {};
            KernelResolveBuffers bounceBuffers;

            bounceResolve.linkWords = tables.linkWords();
            bounceBuffers.rays = bounceRays.data();
            bounceBuffers.hitSurface = bounceSurface.data();
            bounceBuffers.hitIds = bounceIds.data();
            if (!resolveHits(tracer, tableBuffers, bounceResolve, bounceBuffers, n, frame.maxCutouts, stop)) {
                return 0;
            }
        }

        KernelShadeParams bounceParams = params;

        bounceParams.bounce[0] = bounce;
        buffers.rays = bounceRays.data();
        buffers.hitSurface = bounceSurface.data();
        buffers.hitIds = bounceIds.data();
        buffers.paths = bouncePaths.data();
        if (!shade(bounceParams, n, bounceColor.data())) {
            return 0;
        }
        if (deep) {
            recordDeep(bounce, n, bounceRays.data(), bounceSurface.data(), bounceIds.data(), bounceColor.data(), bouncePaths.data());
        }
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t pixel = bouncePaths[i].counters[0];

            for (std::size_t c = 0; c < 4; ++c) {
                color[pixel * 4 + c] += bounceColor[i * 4 + c];
            }
        }
    }

    if (marchesVolumes && !deep) {
        if (additiveColor.empty()) {
            additiveColor.assign(count * 4, 0.f);
        }
        for (std::size_t i = 0; i < count; ++i) {
            const float transmitted = volumeTransmittance[i];

            for (std::size_t c = 0; c < 4; ++c) {
                const float through = (absorbs && c < 3) ? volumeTransmittanceRgb[i * 3 + c] : transmitted;

                color[i * 4 + c] *= through;
                additiveColor[i * 4 + c] = additiveColor[i * 4 + c] * through + volumeColor[i * 4 + c];
            }
        }
    }

    const std::uint32_t* hitGeometry = hits.geometry;
    std::vector<std::uint32_t> crossedGeometry;

    if (recordsCrossings) {
        crossedGeometry.assign(hits.geometry, hits.geometry + count);
        for (std::size_t i = 0; i < count; ++i) {
            const std::int32_t crossed = crossingSource[i];

            if (crossed < 0) {
                continue;
            }

            const UtilityVolumeSource& source = (*volumes.sources)[static_cast<std::size_t>(crossed)];
            const float rayTMax = rays[7 * count + i];

            depth[i] = wavefrontWindowDepth(params, rayTMax > 0.f ? crossingT[i] / rayTMax : 0.f);
            primId[i] = source.primId;
            instanceId[i] = source.instanceId;
            for (std::uint32_t level = 0; level < 3; ++level) {
                const std::uint32_t aov = kKernelAovCryptoObject + level;

                if ((dataAovs >> aov) & 1u) {
                    std::memcpy(&aovOut[kernelDataAovStart(dataAovs, aov) * count + i], &source.crypto[level], sizeof(float));
                }
            }
            // The film and Cryptomatte take a pixel's planes only where its ray hit something, so a volume in front
            // of nothing has to count as a hit for its ids and depth to land.
            if (crossedGeometry[i] == Tracer::kNoHit) {
                crossedGeometry[i] = kWavefrontVolumeHit;
            }
        }
        hitGeometry = crossedGeometry.data();
    }

    if (wanted.has(UtilityAov::Volume) && (!marchesVolumes || deep)) {
        volumeColor.assign(count * 4, 0.f);
    }

    WavefrontTile tile;

    tile.rect = rect;
    tile.hitGeometry = hitGeometry;
    tile.weight = weights.data();
    const std::pair<UtilityAov, const void*> planes[] = {
        { UtilityAov::Color, color.data() },
        { UtilityAov::Depth, depth.data() },
        { UtilityAov::PrimId, primId.data() },
        { UtilityAov::InstanceId, instanceId.data() },
        { UtilityAov::Volume, volumeColor.data() },
    };

    for (const std::pair<UtilityAov, const void*>& plane : planes) {
        if (wanted.has(plane.first)) {
            tile.setPlane(plane.first, plane.second);
        }
    }
    for (std::size_t index = 0; index < kUtilityAovCount; ++index) {
        const UtilityAov aov = static_cast<UtilityAov>(index);

        if (index < 32 && ((dataAovs >> index) & 1u)) {
            tile.setPlane(aov, aovOut.data() + wavefrontDataAovOffset(dataAovs, aov, count));
        }
    }
    if (lightGroups > 0) {
        tile.lightGroups = aovOut.data() + wavefrontLightGroupOffset(dataAovs, 0, count);
    }
    tile.additiveColor = additiveColor.empty() ? nullptr : additiveColor.data();
    tile.background = wavefrontShowsBackground(frame, tables);
    film.writeTile(tile);

    return deepest;
}
} // anon namespace

WavefrontCpu::WavefrontCpu()
    : _tracer(new EmbreeTracer())
{
}

WavefrontCpu::~WavefrontCpu()
{
}

bool
WavefrontCpu::render(const UtilityScene::Snapshot& snapshot,
                     const WavefrontFrame& frame,
                     WavefrontFilm& film,
                     const std::atomic<bool>& stop,
                     int threads)
{
    wavefrontRequireUnwrap(frame);
    _tracer->setPointMode(wavefrontTracerPointShape(frame.pointShape), frame.pointBlend == WavefrontPointBlend::Additive);
    utilityProfile::markPhase("cpu: tracer update");
    if (!_tracer->update(snapshot, threads, &stop)) {
        return false;
    }
    utilityProfile::markPhase("cpu: shade tables");
    if (!_shadeTables.update(snapshot, &stop)) {
        return false;
    }
    utilityProfile::markPhase("cpu: volume grids");
    if (!updateVolumes(snapshot, stop, threads)) {
        return false;
    }
    utilityProfile::markPhase("cpu: film tiles");
    if (!film.prepareTiles(stop, threads)) {
        return false;
    }
    utilityProfile::markPhase("cpu: trace tiles");

    const std::vector<WavefrontRect> tiles = splitIntoTiles(frame.window);
    const bool drawsPoints = UtilityScene::hasPoints(snapshot);
    TileVolumes volumes;

    volumes.sources = &_volumes.sources;
    volumes.lights.lights = _volumes.lights.data();
    volumes.lights.count = _volumes.lights.size();
    volumes.lights.data = _shadeTables.buffers().lightData;
    volumes.lights.dataCount = _shadeTables.buffers().lightDataCount;
    if (_shadeTables.domeMeanRadiance().size() == 3 * _volumes.lights.size()) {
        volumes.lights.domeMeanRadiance = _shadeTables.domeMeanRadiance().data();
    }

    resetTraceCounts();
    parallelForOnGlobalPool(static_cast<int>(tiles.size()), threads, [&](int index) {
        if (!stop.load(std::memory_order_relaxed)) {
            std::uint64_t shadowRays = 0;

            noteBounceTraced(renderTile(frame, tiles[index], *_tracer, _shadeTables, drawsPoints, volumes, film, stop, shadowRays));
            noteShadowRaysTraced(shadowRays);
        }
    });
    utilityProfile::markPhase("cpu: tiles traced");

    return !stop.load();
}

bool
WavefrontCpu::updateVolumes(const UtilityScene::Snapshot& snapshot,
                            const std::atomic<bool>& stop,
                            int threads)
{
    return utilityVolumeUpdateSources(snapshot, _shadeTables.buffers(), stop, threads, &_volumes);
}

NATRON_NAMESPACE_EXIT
