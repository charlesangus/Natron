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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <vector>

#include <gtest/gtest.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/AnalyticRasterKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuRaster.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuTexture.h"
#include "Gpu/GpuTestDevice.h"
#endif

NATRON_NAMESPACE_USING

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kNoHit = 0xffffffffu;
constexpr std::uint32_t kWidth = 32;
constexpr std::uint32_t kHeight = 32;
constexpr std::uint32_t kTexels = kWidth * kHeight;
constexpr std::uint32_t kJitters = 4;
// The camera looks down -z, a world unit to a pixel, from the near plane at z = kNear to the far one at z = kFar.
constexpr double kNear = 10.;
constexpr double kFar = -10.;
// Samples closer than this to a triangle's edge, in pixels, are left out of the comparisons: there the GPU's
// single-precision roots and the reference's double-precision test may round to different sides.
constexpr double kEdgeTolerance = 1e-3;
constexpr double kDepthTolerance = 1e-3;

const double kJitter[kJitters][2] = { { -0.27, -0.11 }, { 0.13, -0.31 }, { -0.09, 0.29 }, { 0.33, 0.07 } };
const float kJitterWeight[kJitters] = { 0.25f, 0.5f, 0.75f, 1.f };

struct Point {
    double x = 0.;
    double y = 0.;
    double z = 0.;
};

// One triangle mesh, its points pointSteps steps of pointCount points each over the shutter, as the raster
// scene's tables hold a deforming geometry.
struct Geometry {
    std::uint32_t pointCount = 0;
    std::uint32_t pointSteps = 1;
    std::vector<float> points;
    std::vector<std::uint32_t> triangles;

    std::uint32_t triangleCount() const { return static_cast<std::uint32_t>(triangles.size() / 3); }
    std::uint32_t spans() const { return std::max(pointSteps, 2u) - 1; }
};

// A placement per geometry, each at the identity.
using Scene = std::vector<Geometry>;

double
binTime(std::uint32_t bin, std::uint32_t bins)
{
    return (bin + 0.5) / bins;
}

// The triangle's corners at a time, the points blended within their span as worldCorners() blends them.
void
cornersAt(const Geometry& geometry, std::uint32_t triangle, double time, Point corners[3])
{
    std::uint32_t span = 0;
    double fraction = 0.;

    if (geometry.pointSteps > 1) {
        const std::uint32_t segments = geometry.pointSteps - 1;
        const double scaled = std::clamp(time, 0., 1.) * segments;

        span = std::min(static_cast<std::uint32_t>(std::floor(scaled)), segments - 1);
        fraction = scaled - span;
    }
    for (int c = 0; c < 3; ++c) {
        const std::uint32_t index = geometry.triangles[3 * triangle + c];
        const float* from = &geometry.points[3 * (span * geometry.pointCount + index)];

        if (geometry.pointSteps > 1) {
            const float* to = from + 3 * geometry.pointCount;

            corners[c] = { from[0] + (to[0] - from[0]) * fraction, from[1] + (to[1] - from[1]) * fraction,
                           from[2] + (to[2] - from[2]) * fraction };
        } else {
            corners[c] = { from[0], from[1], from[2] };
        }
    }
}

Point
rayOrigin(std::uint32_t x, std::uint32_t y, std::uint32_t jitter)
{
    return { x + 0.5 + kJitter[jitter][0], y + 0.5 + kJitter[jitter][1], kNear };
}

double
segmentDistance(const Point& o, const Point& a, const Point& b)
{
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double length = dx * dx + dy * dy;
    const double s = length > 0. ? std::clamp(((o.x - a.x) * dx + (o.y - a.y) * dy) / length, 0., 1.) : 0.;

    return std::hypot(o.x - (a.x + s * dx), o.y - (a.y + s * dy));
}

struct Sample {
    bool covered = false;
    bool ambiguous = false;
};

// Whether the ray down -z from o meets the triangle: the brute-force point-in-triangle test.
Sample
sampleTriangle(const Point corners[3], const Point& o)
{
    double e[3];

    for (int k = 0; k < 3; ++k) {
        const Point& a = corners[k];
        const Point& b = corners[(k + 1) % 3];

        e[k] = (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
    }

    Sample s;

    s.covered = ((e[0] >= 0. && e[1] >= 0. && e[2] >= 0.) || (e[0] <= 0. && e[1] <= 0. && e[2] <= 0.)) && e[0] + e[1] + e[2] != 0.;
    for (int k = 0; k < 3; ++k) {
        s.ambiguous = s.ambiguous || segmentDistance(o, corners[k], corners[(k + 1) % 3]) < kEdgeTolerance;
    }

    return s;
}

// Where the ray down -z from o crosses the triangle's plane, as a distance from the near plane.
double
depthOf(const Point corners[3], const Point& o)
{
    const double e1[3] = { corners[1].x - corners[0].x, corners[1].y - corners[0].y, corners[1].z - corners[0].z };
    const double e2[3] = { corners[2].x - corners[0].x, corners[2].y - corners[0].y, corners[2].z - corners[0].z };
    const double n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
    const double toPlane = (corners[0].x - o.x) * n[0] + (corners[0].y - o.y) * n[1] + (corners[0].z - o.z) * n[2];

    return toPlane / -n[2];
}

// The time mask a texel's list should hold for a triangle, and whether any of its samples is too close to call.
void
expectedMask(const Geometry& geometry, std::uint32_t triangle, std::uint32_t bins, std::uint32_t x, std::uint32_t y,
             std::uint64_t& mask, std::uint64_t& ambiguous)
{
    mask = 0;
    ambiguous = 0;
    for (std::uint32_t b = 0; b < bins; ++b) {
        Point corners[3];

        cornersAt(geometry, triangle, binTime(b, bins), corners);

        const Sample s = sampleTriangle(corners, rayOrigin(x, y, b % kJitters));

        if (s.covered) {
            mask |= std::uint64_t(1) << b;
        }
        if (s.ambiguous) {
            ambiguous |= std::uint64_t(1) << b;
        }
    }
}

void
addTriangle(Geometry& geometry, const std::vector<std::array<Point, 3>>& steps)
{
    const std::uint32_t first = geometry.pointCount;

    geometry.pointSteps = static_cast<std::uint32_t>(steps.size());
    for (std::uint32_t c = 0; c < 3; ++c) {
        geometry.triangles.push_back(first + c);
    }
    geometry.pointCount += 3;

    std::vector<float> points;

    for (std::uint32_t s = 0; s < steps.size(); ++s) {
        points.insert(points.end(), geometry.points.begin() + 3 * s * first, geometry.points.begin() + 3 * (s * first + first));
        for (const Point& p : steps[s]) {
            points.push_back(static_cast<float>(p.x));
            points.push_back(static_cast<float>(p.y));
            points.push_back(static_cast<float>(p.z));
        }
    }
    geometry.points = std::move(points);
}

std::array<Point, 3>
moved(const std::array<Point, 3>& corners, double dx, double dy, double dz)
{
    std::array<Point, 3> out = corners;

    for (Point& p : out) {
        p.x += dx;
        p.y += dy;
        p.z += dz;
    }

    return out;
}

struct ResolveRange {
    std::uint32_t firstBin = 0;
    std::uint32_t binCount = 0;
};

struct Lists {
    std::vector<std::uint32_t> counts;
    std::vector<std::uint32_t> keys;
    std::vector<std::uint32_t> masks;
    std::uint32_t overflow = 0;
    std::vector<float> rays;
    std::vector<float> weights;
    std::vector<float> hitValues;
    std::vector<std::uint32_t> hitIds;

    std::uint64_t maskOf(std::uint32_t texel, std::uint32_t slotCount, std::uint32_t placement, std::uint32_t primitive) const
    {
        std::uint64_t mask = 0;
        const std::uint32_t stored = std::min(counts[texel], slotCount);

        for (std::uint32_t i = 0; i < stored; ++i) {
            const std::uint32_t entry = texel * slotCount + i;

            if (keys[2 * entry] == placement && keys[2 * entry + 1] == primitive) {
                mask |= std::uint64_t(masks[2 * entry]) | (std::uint64_t(masks[2 * entry + 1]) << 32);
            }
        }

        return mask;
    }
};

class NatronUtilityAnalyticRaster : public gputest::SkippableTest {
protected:
    void SetUp() override
    {
        const gpu::GpuStatus s = gputest::createDevice(_device);

        GPUTEST_DEVICE_OR_SKIP_TEST(s.ok(), s.message);
        if (!_device->supportsRayQuery()) {
            GPUTEST_SKIP_TEST() << "the device reads no tables by their address";
        }
        if (!_device->info().rasterVisibility) {
            GPUTEST_SKIP_TEST() << "the device cannot draw a visibility buffer";
        }
        _registry.reset(new gpu::GpuKernelRegistry(*_device));
        _coverage = _registry->registerRaster(analyticCoverageRasterDesc());
        _resolve = _registry->registerKernel(analyticResolveKernelDesc());
    }

    void TearDown() override
    {
        if (_device) {
            _device->waitIdle();
        }
        _registry.reset();
        _device.reset();
        _check.expectClean("the test");
    }

    void stage(const void* data, std::size_t bytes, gpu::GpuBuffer& out)
    {
        const gpu::GpuStatus s = gpu::GpuBuffer::createStaging(*_device, std::max<std::size_t>(bytes, 16),
                                                               gpu::kGpuBufferDefaultUsage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, out);

        ASSERT_TRUE(s.ok()) << s.message;
        std::memcpy(out.mapped(), data, bytes);
    }

    void deviceBuffer(std::size_t bytes, gpu::GpuBuffer& out)
    {
        const gpu::GpuStatus s = gpu::GpuBuffer::createDeviceLocal(*_device, bytes, gpu::kGpuBufferDefaultUsage, out);

        ASSERT_TRUE(s.ok()) << s.message;
    }

    void readback(std::size_t bytes, gpu::GpuBuffer& out)
    {
        const gpu::GpuStatus s = gpu::GpuBuffer::createStaging(*_device, bytes, gpu::kGpuBufferDefaultUsage, out);

        ASSERT_TRUE(s.ok()) << s.message;
    }

    static void split(VkDeviceAddress address, std::uint32_t& low, std::uint32_t& high)
    {
        low = static_cast<std::uint32_t>(address);
        high = static_cast<std::uint32_t>(address >> 32);
    }

    // Draws every triangle of the scene into lists of `slotCount` entries over `bins` bins and, when range.binCount is not
    // 0, resolves that range of bins into hits.
    void run(const Scene& scene, std::uint32_t bins, std::uint32_t slotCount, const ResolveRange& range, Lists& out)
    {
        const std::uint32_t placements = static_cast<std::uint32_t>(scene.size());
        std::vector<gpu::GpuBuffer> points(placements);
        std::vector<gpu::GpuBuffer> triangles(placements);

        for (std::uint32_t p = 0; p < placements; ++p) {
            ASSERT_NO_FATAL_FAILURE(stage(scene[p].points.data(), scene[p].points.size() * sizeof(float), points[p]));
            ASSERT_NO_FATAL_FAILURE(stage(scene[p].triangles.data(), scene[p].triangles.size() * sizeof(std::uint32_t), triangles[p]));
        }

        const float transformRows[5][4] = { { 0.f, 0.f, 0.f, 0.f }, { 1.f, 0.f, 0.f, 0.f }, { 0.f, 1.f, 0.f, 0.f }, { 0.f, 0.f, 1.f, 0.f }, { 0.f, 0.f, 0.f, 1.f } };
        gpu::GpuBuffer transforms;

        ASSERT_NO_FATAL_FAILURE(stage(transformRows, sizeof(transformRows), transforms));

        std::vector<std::array<std::uint32_t, 4>> tableRows(1 + 3 * placements);

        split(transforms.deviceAddress(*_device), tableRows[0][0], tableRows[0][1]);
        for (std::uint32_t p = 0; p < placements; ++p) {
            const std::uint32_t geometryRow = 1 + placements + 2 * p;

            tableRows[1 + p] = { p, 0, geometryRow, 0 };
            split(points[p].deviceAddress(*_device), tableRows[geometryRow][0], tableRows[geometryRow][1]);
            split(triangles[p].deviceAddress(*_device), tableRows[geometryRow][2], tableRows[geometryRow][3]);
            tableRows[geometryRow + 1] = { scene[p].pointCount, scene[p].pointSteps, 0, 0 };
        }

        gpu::GpuBuffer tables;

        ASSERT_NO_FATAL_FAILURE(stage(tableRows.data(), tableRows.size() * sizeof(tableRows[0]), tables));

        std::vector<std::uint32_t> instanceRows;

        for (std::uint32_t p = 0; p < placements; ++p) {
            instanceRows.push_back(p);
            instanceRows.push_back(0);
        }

        gpu::GpuBuffer instances;

        ASSERT_NO_FATAL_FAILURE(stage(instanceRows.data(), instanceRows.size() * sizeof(std::uint32_t), instances));

        KernelAnalyticFrame frame {};
        const float halfWidth = kWidth / 2.f;
        const float halfHeight = kHeight / 2.f;
        const float nearAtCentre[3] = { halfWidth, halfHeight, static_cast<float>(kNear) };
        const float farAtCentre[3] = { halfWidth, halfHeight, static_cast<float>(kFar) };
        const float perX[3] = { halfWidth, 0.f, 0.f };
        const float perY[3] = { 0.f, halfHeight, 0.f };

        std::memcpy(frame.nearAtCentre, nearAtCentre, sizeof(nearAtCentre));
        std::memcpy(frame.nearPerX, perX, sizeof(perX));
        std::memcpy(frame.nearPerY, perY, sizeof(perY));
        std::memcpy(frame.farAtCentre, farAtCentre, sizeof(farAtCentre));
        std::memcpy(frame.farPerX, perX, sizeof(perX));
        std::memcpy(frame.farPerY, perY, sizeof(perY));
        frame.bins = bins;
        frame.slotCount = slotCount;
        frame.windowWidth = kWidth;
        frame.windowHeight = kHeight;
        frame.jitterCount = kJitters;
        frame.staticJitters = kJitters;
        for (std::uint32_t j = 0; j < kJitters; ++j) {
            frame.jitters[j][0] = static_cast<float>(kJitter[j][0]);
            frame.jitters[j][1] = static_cast<float>(kJitter[j][1]);
            frame.jitterWeights[j] = kJitterWeight[j];
        }

        std::uint32_t binJitter[kKernelAnalyticMaxBins];

        for (std::uint32_t b = 0; b < kKernelAnalyticMaxBins; ++b) {
            binJitter[b] = b % kJitters;
        }
        setAnalyticBinJitters(frame, binJitter, bins);

        gpu::GpuBuffer frameBuffer;

        ASSERT_NO_FATAL_FAILURE(stage(&frame, sizeof(frame), frameBuffer));

        const std::size_t countBytes = kTexels * sizeof(std::uint32_t);
        const std::size_t slotBytes = std::size_t(kTexels) * slotCount * 2 * sizeof(std::uint32_t);
        gpu::GpuBuffer counts, keys, masks, overflow;

        ASSERT_NO_FATAL_FAILURE(deviceBuffer(countBytes, counts));
        ASSERT_NO_FATAL_FAILURE(deviceBuffer(slotBytes, keys));
        ASSERT_NO_FATAL_FAILURE(deviceBuffer(slotBytes, masks));
        ASSERT_NO_FATAL_FAILURE(deviceBuffer(16, overflow));

        // No triangle is drawn into the statics, and with cutouts off the resolve never reads the cutout tables,
        // which any buffer stands in for.
        const std::size_t staticBytes = std::size_t(kJitters) * kTexels * 2 * sizeof(std::uint32_t);
        gpu::GpuBuffer statics, unread;

        ASSERT_NO_FATAL_FAILURE(deviceBuffer(staticBytes, statics));
        ASSERT_NO_FATAL_FAILURE(deviceBuffer(16, unread));

        const std::size_t rayCount = std::size_t(range.binCount) * kTexels;
        const std::size_t hitCount = std::max<std::size_t>(rayCount, 1);
        gpu::GpuBuffer rays, weights, hitValues, hitIds;

        ASSERT_NO_FATAL_FAILURE(deviceBuffer(9 * hitCount * sizeof(float), rays));
        ASSERT_NO_FATAL_FAILURE(deviceBuffer(hitCount * sizeof(float), weights));
        ASSERT_NO_FATAL_FAILURE(deviceBuffer(3 * hitCount * sizeof(float), hitValues));
        ASSERT_NO_FATAL_FAILURE(deviceBuffer(3 * hitCount * sizeof(std::uint32_t), hitIds));

        gpu::GpuBuffer countsBack, keysBack, masksBack, overflowBack, raysBack, weightsBack, hitValuesBack, hitIdsBack;

        ASSERT_NO_FATAL_FAILURE(readback(countBytes, countsBack));
        ASSERT_NO_FATAL_FAILURE(readback(slotBytes, keysBack));
        ASSERT_NO_FATAL_FAILURE(readback(slotBytes, masksBack));
        ASSERT_NO_FATAL_FAILURE(readback(16, overflowBack));
        ASSERT_NO_FATAL_FAILURE(readback(9 * hitCount * sizeof(float), raysBack));
        ASSERT_NO_FATAL_FAILURE(readback(hitCount * sizeof(float), weightsBack));
        ASSERT_NO_FATAL_FAILURE(readback(3 * hitCount * sizeof(float), hitValuesBack));
        ASSERT_NO_FATAL_FAILURE(readback(3 * hitCount * sizeof(std::uint32_t), hitIdsBack));

        std::unique_ptr<gpu::GpuTexture> colour;
        gpu::GpuStatus s = gpu::GpuTexture::createAttachment(*_device, kWidth, kHeight, VK_FORMAT_R32G32_UINT, colour);

        ASSERT_TRUE(s.ok()) << s.message;

        std::unique_ptr<gpu::GpuRecordContext> ctx;

        s = gpu::GpuRecordContext::createRaster(*_registry, ctx);
        ASSERT_TRUE(s.ok()) << s.message;
        ASSERT_TRUE(ctx->fillBuffer(counts, countBytes, 0).ok());
        ASSERT_TRUE(ctx->fillBuffer(keys, slotBytes, kNoHit).ok());
        ASSERT_TRUE(ctx->fillBuffer(masks, slotBytes, 0).ok());
        ASSERT_TRUE(ctx->fillBuffer(overflow, 16, 0).ok());
        ASSERT_TRUE(ctx->fillBuffer(statics, staticBytes, kNoHit).ok());
        ASSERT_TRUE(ctx->fillBuffer(unread, 16, 0).ok());

        s = ctx->beginRasterUint(*colour, { kNoHit, kNoHit, 0u, 0u });
        ASSERT_TRUE(s.ok()) << s.message;
        for (std::uint32_t p = 0; p < placements; ++p) {
            KernelAnalyticParams params {};
            const float viewProjection[4][4] = { { 2.f / kWidth, 0.f, 0.f, 0.f },
                                                 { 0.f, 2.f / kHeight, 0.f, 0.f },
                                                 { 0.f, 0.f, static_cast<float>(-1. / (kNear - kFar)), 0.f },
                                                 { -1.f, -1.f, static_cast<float>(kNear / (kNear - kFar)), 1.f } };

            std::memcpy(params.viewProjection, viewProjection, sizeof(viewProjection));
            split(instances.deviceAddress(*_device), params.instancesLow, params.instancesHigh);
            split(tables.deviceAddress(*_device), params.tablesLow, params.tablesHigh);
            params.size[0] = kWidth;
            params.size[1] = kHeight;
            params.firstInstance = p;
            params.spans = scene[p].spans();
            params.pad = 1.f;

            s = ctx->draw(_coverage, gpu::GpuRasterBlend::Replace, { &frameBuffer, &counts, &keys, &masks, &overflow },
                          std::as_bytes(std::span(&params, 1)), 6 * scene[p].triangleCount() * params.spans, 1);
            ASSERT_TRUE(s.ok()) << s.message;
        }
        s = ctx->endRaster();
        ASSERT_TRUE(s.ok()) << s.message;

        if (range.binCount > 0) {
            KernelAnalyticResolveParams params {};

            split(tables.deviceAddress(*_device), params.tablesLow, params.tablesHigh);
            params.count = static_cast<std::uint32_t>(rayCount);
            params.sliceStride = kTexels;
            params.firstBin = range.firstBin;
            params.binCount = range.binCount;
            params.tileWidth = kWidth;
            params.tileHeight = kHeight;
            params.firstTexel = 0;
            params.listTexels = kTexels;
            params.cutouts = 0;

            s = ctx->dispatch(_resolve,
                              { &frameBuffer, &counts, &keys, &masks, &rays, &weights, &hitValues, &hitIds, &statics, &unread,
                                &unread, &unread, &unread, &unread, &unread },
                              params, { static_cast<std::uint32_t>(rayCount), 1, 1 });
            ASSERT_TRUE(s.ok()) << s.message;
        }

        ASSERT_TRUE(ctx->copyBuffer(counts, 0, countsBack, 0, countBytes).ok());
        ASSERT_TRUE(ctx->copyBuffer(keys, 0, keysBack, 0, slotBytes).ok());
        ASSERT_TRUE(ctx->copyBuffer(masks, 0, masksBack, 0, slotBytes).ok());
        ASSERT_TRUE(ctx->copyBuffer(overflow, 0, overflowBack, 0, 16).ok());
        if (range.binCount > 0) {
            ASSERT_TRUE(ctx->copyBuffer(rays, 0, raysBack, 0, 9 * rayCount * sizeof(float)).ok());
            ASSERT_TRUE(ctx->copyBuffer(weights, 0, weightsBack, 0, rayCount * sizeof(float)).ok());
            ASSERT_TRUE(ctx->copyBuffer(hitValues, 0, hitValuesBack, 0, 3 * rayCount * sizeof(float)).ok());
            ASSERT_TRUE(ctx->copyBuffer(hitIds, 0, hitIdsBack, 0, 3 * rayCount * sizeof(std::uint32_t)).ok());
        }
        s = ctx->submitAndWait();
        ASSERT_TRUE(s.ok()) << s.message;

        const auto words = [](const gpu::GpuBuffer& buffer, std::size_t count, std::vector<std::uint32_t>& to) {
            to.resize(count);
            std::memcpy(to.data(), buffer.mapped(), count * sizeof(std::uint32_t));
        };
        const auto floats = [](const gpu::GpuBuffer& buffer, std::size_t count, std::vector<float>& to) {
            to.resize(count);
            std::memcpy(to.data(), buffer.mapped(), count * sizeof(float));
        };

        words(countsBack, kTexels, out.counts);
        words(keysBack, std::size_t(kTexels) * slotCount * 2, out.keys);
        words(masksBack, std::size_t(kTexels) * slotCount * 2, out.masks);
        std::memcpy(&out.overflow, overflowBack.mapped(), sizeof(std::uint32_t));
        if (range.binCount > 0) {
            floats(raysBack, 9 * rayCount, out.rays);
            floats(weightsBack, rayCount, out.weights);
            floats(hitValuesBack, 3 * rayCount, out.hitValues);
            words(hitIdsBack, 3 * rayCount, out.hitIds);
        }
    }

    // Every texel's mask for the scene's only triangle against the brute-force test at each bin's time, leaving out
    // the samples too close to an edge to call.
    void expectMasksMatch(const Scene& scene, std::uint32_t bins, std::uint32_t slotCount, const Lists& lists)
    {
        std::uint32_t compared = 0;
        std::uint32_t skipped = 0;
        std::uint32_t covered = 0;

        for (std::uint32_t y = 0; y < kHeight; ++y) {
            for (std::uint32_t x = 0; x < kWidth; ++x) {
                std::uint64_t expected;
                std::uint64_t ambiguous;

                expectedMask(scene[0], 0, bins, x, y, expected, ambiguous);

                const std::uint64_t got = lists.maskOf(y * kWidth + x, slotCount, 0, 0);

                EXPECT_EQ(got & ~ambiguous, expected & ~ambiguous) << "texel " << x << ", " << y;
                for (std::uint32_t b = 0; b < bins; ++b) {
                    const std::uint64_t bit = std::uint64_t(1) << b;

                    if (ambiguous & bit) {
                        ++skipped;
                    } else {
                        ++compared;
                        covered += (expected & bit) != 0;
                    }
                }
            }
        }
        EXPECT_GT(covered, 1000u);
        EXPECT_LE(skipped * 100, compared) << skipped << " of " << compared << " samples were too close to an edge to compare";
    }

    gputest::ValidationCheck _check;
    std::unique_ptr<gpu::GpuDevice> _device;
    std::unique_ptr<gpu::GpuKernelRegistry> _registry;
    gpu::GpuRasterId _coverage {};
    gpu::GpuKernelId _resolve {};
};

} // anon namespace

// A triangle sliding across the window in one span: each texel's mask holds exactly the bins whose jittered ray
// the triangle covers at the bin's time.
GPU_TEST_F(NatronUtilityAnalyticRaster, ATranslatingTrianglesMasksMatchThePerBinTest)
{
    const std::uint32_t bins = 32;
    const std::uint32_t slotCount = 4;
    const std::array<Point, 3> start = { Point { 4.31, 5.17, 0. }, Point { 17.73, 8.41, 0. }, Point { 9.12, 19.67, 0. } };
    Scene scene(1);

    addTriangle(scene[0], { start, moved(start, 9.37, 3.83, 0.) });

    Lists lists;

    ASSERT_NO_FATAL_FAILURE(run(scene, bins, slotCount, ResolveRange(), lists));
    EXPECT_EQ(lists.overflow, 0u);
    for (std::uint32_t texel = 0; texel < kTexels; ++texel) {
        EXPECT_LE(lists.counts[texel], 1u) << "texel " << texel;
    }
    expectMasksMatch(scene, bins, slotCount, lists);
}

// A triangle turning a quarter circle about a point inside it, as point steps whose spans each draw a hull of their
// own: the hulls of one texel merge into one triangle's mask, which matches the per-bin test over the same steps.
GPU_TEST_F(NatronUtilityAnalyticRaster, ARotatingTrianglesMasksMatchThePerBinTest)
{
    const std::uint32_t bins = 64;
    const std::uint32_t steps = 9;
    const std::uint32_t slotCount = steps - 1;
    const Point centre { 16.21, 15.87, 0. };
    const Point offsets[3] = { { -9.33, -4.12, 0. }, { 8.71, -6.23, 0. }, { 1.13, 10.42, 0. } };
    std::vector<std::array<Point, 3>> path;

    for (std::uint32_t s = 0; s < steps; ++s) {
        const double angle = 0.5 * M_PI * s / (steps - 1);
        const double c = std::cos(angle);
        const double n = std::sin(angle);
        std::array<Point, 3> corners;

        for (int k = 0; k < 3; ++k) {
            corners[k] = { centre.x + c * offsets[k].x - n * offsets[k].y, centre.y + n * offsets[k].x + c * offsets[k].y, 0. };
        }
        path.push_back(corners);
    }

    Scene scene(1);

    addTriangle(scene[0], path);

    Lists lists;

    ASSERT_NO_FATAL_FAILURE(run(scene, bins, slotCount, ResolveRange(), lists));
    EXPECT_EQ(lists.overflow, 0u);
    expectMasksMatch(scene, bins, slotCount, lists);
}

// Six overlapping triangles over lists of four: each texel counts every triangle that covers it, the texels with more
// than four are the ones the overflow count holds, and the four entries the others keep are still exact.
GPU_TEST_F(NatronUtilityAnalyticRaster, MoreTrianglesThanSlotsRaiseTheOverflowCount)
{
    const std::uint32_t bins = 8;
    const std::uint32_t slotCount = 4;
    const std::uint32_t triangles = 6;
    Scene scene(1);

    for (std::uint32_t k = 0; k < triangles; ++k) {
        const std::array<Point, 3> corners = { Point { 2.13 + 2.07 * k, 3.07, 0. }, Point { 29.41, 4.19 + 1.03 * k, 0. },
                                               Point { 6.37, 28.53 - 1.31 * k, 0. } };

        addTriangle(scene[0], { corners });
    }

    Lists lists;

    ASSERT_NO_FATAL_FAILURE(run(scene, bins, slotCount, ResolveRange(), lists));

    std::uint32_t overflowing = 0;
    std::uint32_t uncertain = 0;

    for (std::uint32_t y = 0; y < kHeight; ++y) {
        for (std::uint32_t x = 0; x < kWidth; ++x) {
            const std::uint32_t texel = y * kWidth + x;
            std::uint32_t covering = 0;
            bool unsure = false;
            std::vector<std::uint64_t> expected(triangles);

            for (std::uint32_t k = 0; k < triangles; ++k) {
                std::uint64_t ambiguous;

                expectedMask(scene[0], k, bins, x, y, expected[k], ambiguous);
                unsure = unsure || ambiguous != 0;
                covering += expected[k] != 0;
            }
            if (unsure) {
                ++uncertain;
                continue;
            }
            EXPECT_EQ(lists.counts[texel], covering) << "texel " << x << ", " << y;
            overflowing += covering > slotCount;
            if (covering <= slotCount) {
                for (std::uint32_t k = 0; k < triangles; ++k) {
                    EXPECT_EQ(lists.maskOf(texel, slotCount, 0, k), expected[k]) << "texel " << x << ", " << y << ", triangle " << k;
                }
            }
        }
    }
    EXPECT_GT(overflowing, 10u);
    EXPECT_GE(lists.overflow, overflowing);
    EXPECT_LE(lists.overflow, overflowing + uncertain);
}

// Two triangles sliding past each other while one moves through the other in depth: over a range of bins each hit is
// the nearer of the triangles covering the bin's ray at the bin's time, at that depth, as the per-bin test finds it.
GPU_TEST_F(NatronUtilityAnalyticRaster, TheResolvePicksTheNearerOfTwoCrossingTriangles)
{
    const std::uint32_t bins = 16;
    const std::uint32_t slotCount = 4;
    const ResolveRange range { 3, 10 };
    const std::array<Point, 3> rising = { Point { 3.19, 4.27, -3.1 }, Point { 21.63, 7.11, -2.4 }, Point { 8.83, 26.37, -2.9 } };
    const std::array<Point, 3> level = { Point { 10.41, 2.93, 0.4 }, Point { 29.17, 12.09, 0.7 }, Point { 14.57, 29.21, 0.2 } };
    Scene scene(2);

    addTriangle(scene[0], { rising, moved(rising, 6.13, 0.71, 5.9) });
    addTriangle(scene[1], { level, moved(level, -5.27, 1.37, 0.) });

    Lists lists;

    ASSERT_NO_FATAL_FAILURE(run(scene, bins, slotCount, range, lists));
    EXPECT_EQ(lists.overflow, 0u);

    const std::size_t count = std::size_t(range.binCount) * kTexels;
    std::uint32_t wins[2] = { 0, 0 };
    std::uint32_t empty = 0;

    for (std::uint32_t i = 0; i < range.binCount; ++i) {
        const std::uint32_t bin = range.firstBin + i;
        const double time = binTime(bin, bins);
        const std::uint32_t jitter = bin % kJitters;

        for (std::uint32_t y = 0; y < kHeight; ++y) {
            for (std::uint32_t x = 0; x < kWidth; ++x) {
                const std::size_t ray = i * std::size_t(kTexels) + y * kWidth + x;
                const Point o = rayOrigin(x, y, jitter);

                EXPECT_NEAR(lists.rays[8 * count + ray], time, 1e-6);
                EXPECT_NEAR(lists.rays[0 * count + ray], o.x, 1e-4);
                EXPECT_NEAR(lists.rays[1 * count + ray], o.y, 1e-4);
                EXPECT_EQ(lists.weights[ray], kJitterWeight[jitter]);

                std::uint32_t nearest = kNoHit;
                double nearestDepth = std::numeric_limits<double>::infinity();
                bool unsure = false;
                double depths[2] = { 0., 0. };
                bool covers[2] = { false, false };

                for (std::uint32_t p = 0; p < 2; ++p) {
                    Point corners[3];

                    cornersAt(scene[p], 0, time, corners);

                    const Sample s = sampleTriangle(corners, o);

                    unsure = unsure || s.ambiguous;
                    covers[p] = s.covered;
                    depths[p] = depthOf(corners, o);
                    if (s.covered && depths[p] < nearestDepth) {
                        nearest = p;
                        nearestDepth = depths[p];
                    }
                }
                if (covers[0] && covers[1] && std::abs(depths[0] - depths[1]) < kDepthTolerance) {
                    unsure = true;
                }
                if (unsure) {
                    continue;
                }
                EXPECT_EQ(lists.hitIds[1 * count + ray], nearest) << "texel " << x << ", " << y << ", bin " << bin;
                if (nearest == kNoHit) {
                    ++empty;
                    EXPECT_EQ(lists.hitIds[0 * count + ray], kNoHit);
                    EXPECT_TRUE(std::isinf(lists.hitValues[0 * count + ray]));
                } else {
                    if (covers[0] && covers[1]) {
                        ++wins[nearest];
                    }
                    EXPECT_EQ(lists.hitIds[0 * count + ray], nearest);
                    EXPECT_EQ(lists.hitIds[2 * count + ray], 0u);
                    EXPECT_NEAR(lists.hitValues[0 * count + ray], nearestDepth, kDepthTolerance)
                        << "texel " << x << ", " << y << ", bin " << bin;
                }
            }
        }
    }
    EXPECT_GT(wins[0], 20u);
    EXPECT_GT(wins[1], 20u);
    EXPECT_GT(empty, 20u);
}

#endif // NATRON_HAVE_GPU
