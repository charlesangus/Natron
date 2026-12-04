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

#include "EdgePush.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/WholeFrame.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectD.h"

#ifdef NATRON_HAVE_GPU
#include <initializer_list>
#include <span>

#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Nodes/Image/GpuRender.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
// The planes of a pixel the node works on: red, green, blue and alpha, in that order.
const int kNPlanes = 4;
const int kAlphaPlane = 3;

// Each result holds four floats a pixel, the size of the whole RGBA extent, so fewer are kept than
// WholeFrameCache's default sized for one plane; two still cover a viewer and a second render.
const std::size_t kFillCacheCapacity = 2;

float
straightColour(float colour,
               float alpha,
               bool sourcePremultiplied)
{
    return (sourcePremultiplied && (alpha > EdgePush::kAlphaEpsilon)) ? (colour / alpha) : colour;
}

// A pixel's nearest seed, as the index of the seed within the extent; kNoSeed with none yet.
const uint32_t kNoSeed = 0xFFFFFFFFu;

// How fast the blend between two pushed colours widens with a pixel's distance to its seed: a pixel
// at distance d averages over a box of half-width kSeamSpread * d, so a seam is crisp at the edge
// and about d / 2 wide at distance d. Mirrored in Kernels/edgepush.slang.
const float kSeamSpread = 0.25f;

// Whether the pixel at index i, in the row at x of width by height, is a seed: it has weight, and it
// or one of its eight neighbours within the extent has less than full weight. The seeds are the
// solid pixels at the boundary of the solid region, so nothing inside it feeds the fill.
bool
isSeed(const std::vector<float>& weights,
       int width,
       int height,
       int x,
       int y)
{
    if (!(weights[(std::size_t)y * width + x] > 0.f)) {
        return false;
    }
    for (int j = std::max(y - 1, 0); j <= std::min(y + 1, height - 1); ++j) {
        for (int i = std::max(x - 1, 0); i <= std::min(x + 1, width - 1); ++i) {
            if (weights[(std::size_t)j * width + i] < 1.f) {
                return true;
            }
        }
    }

    return false;
}

// Of the seeds a and b, the one nearer to (x, y), the lower index when equally near; kNoSeed is
// the farthest. The squared distance wraps in 32 bits as the device's does.
uint32_t
nearerSeed(uint32_t a,
           uint32_t b,
           int width,
           int x,
           int y)
{
    if (a == kNoSeed) {
        return b;
    }
    if (b == kNoSeed) {
        return a;
    }
    const auto distance = [&](uint32_t s) {
        const uint32_t dx = (uint32_t)(int)((int)(s % (uint32_t)width) - x);
        const uint32_t dy = (uint32_t)(int)((int)(s / (uint32_t)width) - y);

        return (uint32_t)(dx * dx + dy * dy);
    };
    const uint32_t da = distance(a);
    const uint32_t db = distance(b);

    return ((db < da) || ((db == da) && (b < a))) ? b : a;
}

// The steps of the jump flood: halving from the largest power of two below the larger side to 1,
// then 1 again.
std::vector<int>
jumpSteps(int width,
          int height)
{
    int step = 1;
    std::vector<int> steps;

    while (step < std::max(width, height)) {
        step *= 2;
    }
    for (step /= 2; step >= 1; step /= 2) {
        steps.push_back(step);
    }
    steps.push_back(1);

    return steps;
}

// The nearest seed of every pixel, found by jump flooding: a pass for each of jumpSteps(), each
// pixel taking the nearest of the seeds held by itself and its eight neighbours at the step. Each
// pass reads one array and writes the other, so a pixel's seed never depends on the order or the
// threads. Pixels with no seed anywhere stay kNoSeed.
bool
nearestSeeds(const std::vector<float>& weights,
             int width,
             int height,
             std::vector<uint32_t>* seeds,
             int nThreads,
             RenderCancellation& cancel)
{
    const std::size_t n = (std::size_t)width * height;
    std::vector<uint32_t> next(n, kNoSeed);

    seeds->assign(n, kNoSeed);
    if (!EdgeFillKit::forEachRow(height, (std::size_t)width, nThreads, cancel, [&](int y) {
            for (int x = 0; x < width; ++x) {
                if (isSeed(weights, width, height, x, y)) {
                    (*seeds)[(std::size_t)y * width + x] = (uint32_t)((std::size_t)y * width + x);
                }
            }
        })) {
        return false;
    }
    const std::vector<int> steps = jumpSteps(width, height);

    for (const int s : steps) {
        if (!EdgeFillKit::forEachRow(height, (std::size_t)width * 9, nThreads, cancel, [&](int y) {
                for (int x = 0; x < width; ++x) {
                    uint32_t best = kNoSeed;
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            const long long sx = (long long)x + (long long)dx * s;
                            const long long sy = (long long)y + (long long)dy * s;
                            if ((sx < 0) || (sy < 0) || (sx >= width) || (sy >= height)) {
                                continue;
                            }
                            best = nearerSeed(best, (*seeds)[(std::size_t)sy * width + sx], width, x, y);
                        }
                    }
                    next[(std::size_t)y * width + x] = best;
                }
            })) {
            return false;
        }
        seeds->swap(next);
    }

    return true;
}

// The mean of the line over [j - radius, j + radius] cut to [0, n - 1], from sums, the running
// totals of the line: sums[k] is the total of the values 0 to k.
float
windowMean(const float* sums,
           int n,
           int j,
           int radius)
{
    const int a = std::max(j - radius, 0);
    const int b = std::min(j + radius, n - 1);
    const float below = (a > 0) ? sums[a - 1] : 0.f;

    return (sums[b] - below) / (float)(b - a + 1);
}

// Sample j of a line of n from its running totals: the mean over a box of half-width
// kSeamSpread * distance, a whole width and the next blended by the fraction, so that the width
// grows smoothly with the distance. The totals are floats, so a sample near the end of a long line
// is exact to about the line's total times 1e-7.
float
spreadSample(const float* sums,
             int n,
             int j,
             float distance)
{
    const float r = std::min(kSeamSpread * distance, (float)n);
    const int whole = (int)r;
    const float fraction = r - (float)whole;
    const float narrow = windowMean(sums, n, j, whole);
    const float wide = windowMean(sums, n, j, whole + 1);
    float kept = narrow * (1.f - fraction);
    const float added = wide * fraction;

    return kept + added;
}

// plane blurred along its rows, then along the columns of the result, by a box whose half-width at
// each pixel is kSeamSpread times its distance, taken from distances, in O(1) a pixel from the
// running totals of each line. Each line is one thread's, summed in order.
bool
spreadPlane(std::vector<float>* plane,
            const std::vector<float>& distances,
            int width,
            int height,
            int nThreads,
            RenderCancellation& cancel)
{
    std::vector<float> rows((std::size_t)width * height);

    if (!EdgeFillKit::forEachRow(height, (std::size_t)width * 8, nThreads, cancel, [&](int y) {
            const float* line = plane->data() + (std::size_t)y * width;
            const float* dist = distances.data() + (std::size_t)y * width;
            float* dst = rows.data() + (std::size_t)y * width;
            std::vector<float> sums(width);
            float total = 0.f;
            for (int x = 0; x < width; ++x) {
                total = total + line[x];
                sums[x] = total;
            }
            for (int x = 0; x < width; ++x) {
                dst[x] = spreadSample(sums.data(), width, x, dist[x]);
            }
        })) {
        return false;
    }

    return EdgeFillKit::forEachRow(width, (std::size_t)height * 8, nThreads, cancel, [&](int x) {
        std::vector<float> sums(height);
        float total = 0.f;
        for (int y = 0; y < height; ++y) {
            total = total + rows[(std::size_t)y * width + x];
            sums[y] = total;
        }
        for (int y = 0; y < height; ++y) {
            (*plane)[(std::size_t)y * width + x] = spreadSample(sums.data(), height, y, distances[(std::size_t)y * width + x]);
        }
    });
}

// The fill: every pixel takes the straight colour of its nearest seed, the solid pixel at the
// boundary of the solid region, and the result is blurred by a box that widens with the pixel's
// distance to its seed, so that a colour reaches however far a pixel is from the matte, a seam
// between two is crisp at the edge and softer the further out it lies. Each
// value is computed by one thread in a fixed order, so the same weights always give the same fill
// whatever nThreads. With no seed the fill is black.
bool
nearestEdgeFill(const std::vector<float>& weights,
                const float* source,
                bool sourcePremultiplied,
                int width,
                int height,
                std::vector<float> fill[3],
                int nThreads,
                RenderCancellation& cancel)
{
    const std::size_t n = (std::size_t)width * height;
    const float* alpha = source + (std::size_t)kAlphaPlane * n;
    std::vector<uint32_t> seeds;

    if (!nearestSeeds(weights, width, height, &seeds, nThreads, cancel)) {
        return false;
    }
    for (int p = 0; p < kAlphaPlane; ++p) {
        fill[p].assign(n, 0.f);
    }
    std::vector<float> distances(n, 0.f);
    if (!EdgeFillKit::forEachRow(height, (std::size_t)width * kAlphaPlane, nThreads, cancel, [&](int y) {
            const std::size_t end = (std::size_t)(y + 1) * width;
            for (std::size_t i = (std::size_t)y * width; i < end; ++i) {
                const uint32_t s = seeds[i];
                if (s == kNoSeed) {
                    continue;
                }
                const uint32_t dx = (uint32_t)(int)((int)(s % (uint32_t)width) - (int)(i % (std::size_t)width));
                const uint32_t dy = (uint32_t)(int)((int)(s / (uint32_t)width) - y);
                distances[i] = std::sqrt((float)(uint32_t)(dx * dx + dy * dy));
                for (int p = 0; p < kAlphaPlane; ++p) {
                    fill[p][i] = straightColour(source[(std::size_t)p * n + s], alpha[s], sourcePremultiplied);
                }
            }
        })) {
        return false;
    }
    for (int p = 0; p < kAlphaPlane; ++p) {
        if (!spreadPlane(&fill[p], distances, width, height, nThreads, cancel)) {
            return false;
        }
    }

    return true;
} // nearestEdgeFill

// The output rows: w * straight + (1 - w) * fill, times the source's alpha with premultiplyOutput;
// the source's alpha is kept. fill is the whole extent's (EdgePushFill::compute()); without it, or
// unless the four channels are processed, the source passes through.
std::function<PassRowFn(const PassScratch&)>
fillWorker(const EdgeFillParams& fill,
           const WholeFrameCache::Result& filled,
           const RectI& extent)
{
    return [fill, filled, extent](const PassScratch& scratch) -> PassRowFn {
        return [&scratch, fill, filled, extent](int row) {
            if ((scratch.nPlanes != kNPlanes) || !filled || filled->empty()) {
                return;
            }
            const int y = scratch.rect.y1 + row;
            const int x1 = std::max(scratch.rect.x1, extent.x1);
            const int x2 = std::min(scratch.rect.x2, extent.x2);
            if ((y < extent.y1) || (y >= extent.y2) || (x1 >= x2)) {
                return;
            }
            const std::size_t extentPixels = (std::size_t)extent.width() * (std::size_t)extent.height();
            const std::size_t offset = (std::size_t)row * scratch.width + (std::size_t)(x1 - scratch.rect.x1);
            const std::size_t at = (std::size_t)(y - extent.y1) * extent.width() + (std::size_t)(x1 - extent.x1);
            const int n = x2 - x1;
            const float* alpha = scratch.plane(0, kAlphaPlane) + offset;
            const float* weights = filled->data() + at;

            for (int p = 0; p < kAlphaPlane; ++p) {
                float* colour = scratch.plane(0, p) + offset;
                const float* fillRow = filled->data() + (std::size_t)(p + 1) * extentPixels + at;
                for (int i = 0; i < n; ++i) {
                    const float w = weights[i];
                    float v;
                    if (w >= 1.f) {
                        v = straightColour(colour[i], alpha[i], fill.sourcePremultiplied);
                    } else if (w > 0.f) {
                        v = w * straightColour(colour[i], alpha[i], fill.sourcePremultiplied) + (1.f - w) * fillRow[i];
                    } else {
                        v = fillRow[i];
                    }
                    colour[i] = fill.premultiplyOutput ? (v * alpha[i]) : v;
                }
            }
        };
    };
} // fillWorker

PassList
edgePushPasses(const EdgePushParams& params,
               const WholeFrameCache::Result& filled = WholeFrameCache::Result(),
               const RectI& extent = RectI(0, 0, 0, 0))
{
    PassList list;
    // Past the source its colour and alpha are 0, and the scratch is the window within the region
    // of definition, the fill extent.
    list.edgeMode = EdgeMode::Black;
    list.clipToRegion = true;
    list.scratchSlots = 1;
    list.resultSlot = 0;
    list.passes.push_back(Pass::point(false /*perPlane*/, fillWorker(params.fill, filled, extent)));

    return list;
}

// A list that only sizes a scratch: its halo makes the scratch the whole fill extent.
PassList
wholeExtentList()
{
    PassList list = edgePushPasses(EdgePushParams());
    Pass halo = Pass::gather(EdgeFillKit::kWholeExtentHalo, EdgeFillKit::kWholeExtentHalo, false /*perPlane*/, std::function<PassRowFn(const PassScratch&)>());

    halo.growX = 0;
    halo.growY = 0;
    list.passes.push_back(std::move(halo));

    return list;
}

#ifdef NATRON_HAVE_GPU
// Mirrors EdgePushParams in Kernels/edgepush.slang.
struct EdgePushGpuParams {
    int32_t extX1 = 0;
    int32_t extY1 = 0;
    uint32_t extWidth = 0;
    uint32_t extHeight = 0;
    uint32_t inWidth = 0;
    uint32_t inHeight = 0;
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    uint32_t step = 0;
    uint32_t pad0 = 0;
    uint32_t flags = 0;
    int32_t srcX1 = 0;
    int32_t srcY1 = 0;
    int32_t srcX2 = 0;
    int32_t srcY2 = 0;
    uint32_t srcOffset = 0;
    uint32_t srcStride = 0;
    uint32_t srcChannels = 0;
    int32_t outX1 = 0;
    int32_t outY1 = 0;
    uint32_t dstOffset = 0;
    uint32_t dstStride = 0;
    uint32_t dstChannels = 0;
    uint32_t pad = 0;
};
static_assert(sizeof(EdgePushGpuParams) == 96);

// Mirrored in Kernels/edgepush.slang.
const uint32_t kGpuFlagSourcePremultiplied = 1;
const uint32_t kGpuFlagPremultiplyOutput = 2;
const uint32_t kGpuFlagFill = 4;

// Every kernel of Kernels/edgepush.slang binds these, in this order.
struct EdgePushGpuBuffers {
    const gpu::GpuBuffer* source = nullptr;
    const gpu::GpuBuffer* weights = nullptr;
    const gpu::GpuBuffer* in = nullptr;
    const gpu::GpuBuffer* flags = nullptr;
    const gpu::GpuBuffer* out = nullptr;
};

bool
dispatchEdgePush(gpu::GpuRecordContext& ctx,
                 gpu::GpuKernelId kernel,
                 const EdgePushGpuBuffers& b,
                 const EdgePushGpuParams& p,
                 uint32_t width,
                 uint32_t height)
{
    if (!width || !height) {
        return true;
    }

    return (bool)ctx.dispatch(kernel, { b.source, b.weights, b.in, b.flags, b.out }, p, { width, height, 1 });
}

// Records renderOp()'s colour output into io.filtered over io.output: EdgeFillKit's weights over
// the whole extent, io.domain, which the pass list's halo makes it; the nearest-edge fill, kept on
// the device; and the composite with the source. With fewer than the four channels processed,
// or no output within the extent, the source passes through, as the CPU passes leave it.
StatusEnum
recordEdgePushGpu(const PassGpuIO& io,
                  const EdgeFillParams& fill,
                  const std::array<double, 3>& luma,
                  double erodeX,
                  double erodeY)
{
    gpu::GpuRecordContext& ctx = io.context;
    const RectI& extent = io.domain;
    RectI overlap;
    const bool fills = (io.nComps == kNPlanes) && io.channels.all() && !PassExec::isEmptyRect(extent) && PassExec::intersectRects(io.output, extent, &overlap) && !PassExec::isEmptyRect(overlap);

    EdgePushGpuParams p;
    p.flags = (fill.sourcePremultiplied ? kGpuFlagSourcePremultiplied : 0u) | (fill.premultiplyOutput ? kGpuFlagPremultiplyOutput : 0u);
    p.extX1 = extent.x1;
    p.extY1 = extent.y1;
    p.extWidth = fills ? (uint32_t)extent.width() : 0u;
    p.extHeight = fills ? (uint32_t)extent.height() : 0u;
    const bool hasSource = EdgeFillKit::gpuViewHasPixels(io.source);
    if (hasSource) {
        if (!EdgeFillKit::gpuViewFloatIndex(io.source, io.source.bounds.x1, io.source.bounds.y1, &p.srcOffset)) {
            return eStatusFailed;
        }
        p.srcX1 = io.source.bounds.x1;
        p.srcY1 = io.source.bounds.y1;
        p.srcX2 = io.source.bounds.x2;
        p.srcY2 = io.source.bounds.y2;
        p.srcStride = (uint32_t)io.source.rowStrideFloats;
        p.srcChannels = (uint32_t)io.source.nComps;
    }
    if (!EdgeFillKit::gpuViewHasPixels(io.filtered) || !io.filtered.bounds.contains(io.output) || PassExec::isEmptyRect(io.output)) {
        return eStatusFailed;
    }
    if (!EdgeFillKit::gpuViewFloatIndex(io.filtered, io.output.x1, io.output.y1, &p.dstOffset)) {
        return eStatusFailed;
    }
    p.dstStride = (uint32_t)io.filtered.rowStrideFloats;
    p.dstChannels = (uint32_t)io.filtered.nComps;
    p.outX1 = io.output.x1;
    p.outY1 = io.output.y1;

    gpu::GpuBuffer* flags = nullptr;
    const std::vector<uint32_t> noFlags(1, 0u);
    if (!ctx.scratch((VkDeviceSize)noFlags.size() * sizeof(uint32_t), flags) || !flags || !ctx.updateBuffer(*flags, 0, std::as_bytes(std::span<const uint32_t>(noFlags.data(), noFlags.size())))) {
        return eStatusFailed;
    }

    EdgePushGpuBuffers b;
    b.source = hasSource ? io.source.buffer : flags;
    b.weights = flags;
    b.in = flags;
    b.flags = flags;
    b.out = io.filtered.buffer;
    if (!fills) {
        p.outWidth = (uint32_t)io.output.width();
        p.outHeight = (uint32_t)io.output.height();

        return dispatchEdgePush(ctx, gpu::GpuKernelId::edgepush_composite, b, p, p.outWidth, p.outHeight) ? eStatusOK : eStatusFailed;
    }

    const uint64_t pixels = (uint64_t)extent.width() * (uint64_t)extent.height();
    if (pixels * kNPlanes > UINT32_MAX) {
        return eStatusFailed;
    }
    gpu::GpuBuffer* weights = nullptr;
    if (!ctx.scratch((VkDeviceSize)pixels * sizeof(float), weights) || !weights) {
        return eStatusFailed;
    }
    const GpuImageView matte = (kEdgePushInputMatte < (int)io.inputs.size()) ? io.inputs[kEdgePushInputMatte] : GpuImageView();
    if (!EdgeFillKit::recordWeightsGpu(ctx, fill, luma.data(), extent, io.source, kAlphaPlane, matte, *weights, erodeX, erodeY)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();

    gpu::GpuBuffer* buffers[2] = { nullptr, nullptr };
    for (gpu::GpuBuffer*& buffer : buffers) {
        if (!ctx.scratch((VkDeviceSize)pixels * kNPlanes * sizeof(float), buffer) || !buffer) {
            return eStatusFailed;
        }
    }

    p.inWidth = p.extWidth;
    p.inHeight = p.extHeight;
    p.outWidth = p.extWidth;
    p.outHeight = p.extHeight;
    b.weights = weights;

    // Each step reads the buffer the last one wrote: the seeds, the jump flood's passes, then the
    // colours with their distances, and their blur; cur is the one the next step reads.
    int cur = 0;
    const auto step = [&](gpu::GpuKernelId kernel, uint32_t jump) {
        EdgePushGpuParams q = p;
        q.step = jump;
        b.in = buffers[cur];
        b.out = buffers[1 - cur];
        if (!dispatchEdgePush(ctx, kernel, b, q, p.extWidth, p.extHeight)) {
            return false;
        }
        ctx.computeBarrier();
        cur = 1 - cur;

        return true;
    };

    b.out = buffers[0];
    if (!dispatchEdgePush(ctx, gpu::GpuKernelId::edgepush_base, b, p, p.extWidth, p.extHeight)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();
    for (const int jump : jumpSteps(extent.width(), extent.height())) {
        if (!step(gpu::GpuKernelId::edgepush_jump, (uint32_t)jump)) {
            return eStatusFailed;
        }
    }
    if (!step(gpu::GpuKernelId::edgepush_resolve, 0)) {
        return eStatusFailed;
    }
    // The scans run one thread a line, so they dispatch a single column or row of threads.
    const auto scan = [&](gpu::GpuKernelId kernel, uint32_t width, uint32_t height) {
        b.in = buffers[cur];
        b.out = buffers[1 - cur];
        if (!dispatchEdgePush(ctx, kernel, b, p, width, height)) {
            return false;
        }
        ctx.computeBarrier();
        cur = 1 - cur;

        return true;
    };
    if (!scan(gpu::GpuKernelId::edgepush_scan_rows, 1, p.extHeight) || !step(gpu::GpuKernelId::edgepush_spread_rows, 0) || !scan(gpu::GpuKernelId::edgepush_scan_cols, p.extWidth, 1) || !step(gpu::GpuKernelId::edgepush_spread_cols, 0)) {
        return eStatusFailed;
    }

    EdgePushGpuParams composite = p;
    composite.flags |= kGpuFlagFill;
    composite.outWidth = (uint32_t)io.output.width();
    composite.outHeight = (uint32_t)io.output.height();
    b.in = buffers[cur];
    b.out = io.filtered.buffer;

    return dispatchEdgePush(ctx, gpu::GpuKernelId::edgepush_composite, b, composite, composite.outWidth, composite.outHeight) ? eStatusOK : eStatusFailed;
} // recordEdgePushGpu
#endif // NATRON_HAVE_GPU

// A float as its exact bits, for a cache key.
std::string
exactKey(double v)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%a|", v);

    return std::string(buf);
}

} // anonymous namespace

bool
EdgePushFill::compute(const EdgeFillParams& params,
                      const double luma[3],
                      const EdgeFillMatte* matte,
                      const RectI& extent,
                      const float* source,
                      double erodeX,
                      double erodeY,
                      int nThreads,
                      RenderCancellation& cancel,
                      std::vector<float>* result)
{
    const int width = extent.width();
    const int height = extent.height();

    result->clear();
    if ((width <= 0) || (height <= 0)) {
        return !cancel.check();
    }
    const std::size_t n = (std::size_t)width * (std::size_t)height;
    const float* alpha = source + (std::size_t)kAlphaPlane * n;
    std::vector<float> weights;

    if (!EdgeFillKit::computeWeights(params, luma, extent, alpha, matte, &weights, erodeX, erodeY, nThreads, cancel)) {
        return false;
    }

    std::vector<float> fill[3];
    if (!nearestEdgeFill(weights, source, params.sourcePremultiplied, width, height, fill, nThreads, cancel)) {
        return false;
    }

    result->resize(n * kNPlanes);
    float* out = result->data();

    return EdgeFillKit::forEachRow(height, (std::size_t)width * kNPlanes, nThreads, cancel, [&](int y) {
        const std::size_t first = (std::size_t)y * width;
        std::copy(weights.begin() + first, weights.begin() + first + width, out + first);
        for (int p = 0; p < kAlphaPlane; ++p) {
            std::copy(fill[p].begin() + first, fill[p].begin() + first + width, out + (std::size_t)(p + 1) * n + first);
        }
    });
} // EdgePushFill::compute

void
EdgePushOp::createKnobs(KnobHolder* holder,
                        const KnobPagePtr& page)
{
    this->holder = holder;
    fillKnobs.createMatteKnobs(holder, page);
    fillKnobs.createOutputKnobs(holder, page);
}

void
EdgePushOp::bindKnobs(const KnobHolder* holder)
{
    this->holder = holder;
    fillKnobs.bind(holder);
}

EdgePushOp::Params
EdgePushOp::bake(const KnobReader& reader) const
{
    Params params;

    params.fill = fillKnobs.read(reader);

    return params;
}

bool
EdgePushOp::isIdentity(const Params& /*params*/,
                       const PassContext& /*context*/) const
{
    return false;
}

PassList
EdgePushOp::passes(const Params& params,
                   const PassContext& context) const
{
    PassList list = wholeExtentList();

    list.passes.front() = edgePushPasses(params).passes.front();
#ifdef NATRON_HAVE_GPU
    double erodeX = 0.;
    double erodeY = 0.;
    EdgeFillKit::erodeRadii(params.fill, context.scale, context.pixelAspectRatio, &erodeX, &erodeY);
    std::array<double, 3> luma;
    EdgeFillKit::workingLuma(holder ? holder->getApp() : AppInstancePtr(), luma.data());
    const bool erodes = EdgeFillKit::canErodeOnGpu(erodeX, erodeY);
    const KnobHolder* node = holder;
    // The edge mask is computed from the source's colour planes, which a query for its own plane
    // does not read. Each seed or colour buffer, four floats a pixel of the whole fill extent, is the
    // largest buffer the recorder allocates; an extent the device cannot bind renders on the CPU.
    list.gpuAccepts = [erodes, node](const GpuQuery& query) {
        if (!erodes || !query.plane.isColorLayer()) {
            return false;
        }
        // Reading the region of definition does not change the node.
        EffectInstance* effect = const_cast<EffectInstance*>(dynamic_cast<const EffectInstance*>(node));
        RectI extent;

        return effect && EdgeFillKit::fillExtentPixels(*effect, query.time, query.view, query.mappedScale, &extent) && wholeFrameFitsGpu(extent, kNPlanes, query.maxScratchBytes);
    };
    const EdgeFillParams fill = params.fill;
    list.gpu = [fill, luma, erodeX, erodeY](const PassGpuIO& io) {
        return recordEdgePushGpu(io, fill, luma, erodeX, erodeY);
    };
#else
    Q_UNUSED(context);
#endif

    return list;
}

std::optional<GpuWeight>
EdgePushOp::gpuWeight(const Params& /*params*/,
                      const PassContext& /*context*/) const
{
    return GpuWeight::filter(kGpuFilterWeightCap);
}

EdgePush::EdgePush(NodePtr node)
    : ImageNode<EdgePushOp>(node)
    , _fill(kEdgePushFillCache, kFillCacheCapacity)
{
    _fill.setOnAbandonedResult(wholeFrameRerenderViewers(this));
}

void
EdgePush::purgeCaches()
{
    _fill.clear();
}

EdgePush::~EdgePush()
{
}

void
EdgePush::initializeKnobs()
{
    ImageNode<EdgePushOp>::initializeKnobs();
    _baker.bindKnobs(this);
    NodePtr node = getNode();
    const KnobLayerSelectPtr maskLayer = _baker.fillKnobs.edgeMaskLayer.lock();
    if (node && maskLayer) {
        node->declareLayerKnob(maskLayer, -1, LayerKnobSpec::eRoleTarget);
    }
}

void
EdgePush::addProducedPlanes(double time,
                            ViewIdx view,
                            std::list<ImageLayerDesc>* planes)
{
    ImageLayerDesc layer;

    if (_baker.fillKnobs.resolveEdgeMaskLayer(*this, getSourceInput(), time, view, &layer)) {
        planes->push_back(layer);
    }
}

void
EdgePush::getRegionsOfInterest(double time,
                               const RenderScale& scale,
                               const RectD& outputRoD,
                               const RectD& renderWindow,
                               ViewIdx view,
                               RoIMap* ret)
{
    ImageNode<EdgePushOp>::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    const EdgePushParams params = _baker.bake(KnobReader(time, view));
    EdgeFillKit::wholeExtentRegionsOfInterest(*this, getSourceInput(), kEdgePushInputMatte, edgeFillMatteReadsInput(params.fill.matte), outputRoD, renderWindow, ret);
}

bool
EdgePush::opPassesInputLayer(int inputNb,
                             const ImageLayerDesc& plane,
                             double time,
                             ViewIdx view,
                             ImageLayerDesc* layer) const
{
    if (inputNb != kEdgePushInputMatte) {
        *layer = plane;

        return true;
    }

    // Resolving only reads knobs and the inputs' layers.
    return const_cast<EdgePush*>(this)->resolveInputPlaneForRender(kEdgePushInputMatte, time, view, layer, NULL);
}

RectI
EdgePush::opPassesInputRoI(int inputNb,
                           double /*time*/,
                           ViewIdx /*view*/,
                           const RectI& outputRect,
                           const RenderScale& /*scale*/) const
{
    if (inputNb != kEdgePushInputMatte) {
        return outputRect;
    }

    return EdgeFillKit::wholeExtentInputRoI(outputRect);
}

bool
EdgePush::clipRegionOfDefinition(double time,
                                 const RenderScale& scale,
                                 ViewIdx view,
                                 const EffectInstancePtr& /*source*/,
                                 const RectI& /*srcRoD*/,
                                 RectI* rod)
{
    const EdgePushParams params = _baker.bake(KnobReader(time, view));

    return EdgeFillKit::joinFillExtent(*this, params.fill.fillExtent, scale, rod);
}

StatusEnum
EdgePush::renderOp(const RenderActionArgs& args,
                   const StagePlan& plan)
{
    const int sourceInput = plan.sourceInput;
    RectI sourceFrame;
    const bool hasFrame = wholeFramePixels(*this, sourceInput, args.time, args.view, args.mappedScale, &sourceFrame);
    if (!hasFrame && wholeFrameSourceIsInfinite(*this, sourceInput, args.time, args.view)) {
        return eStatusFailed;
    }

    const EdgePushParams params = _baker.bake(KnobReader(args.time, args.view));
    RectI extent;
    if (!passScratchRect(*this, plan, wholeExtentList(), args.roi, args.time, args.mappedScale, args.view, &extent)) {
        return eStatusFailed;
    }

    ImageLayerDesc maskLayer;
    const bool hasMaskLayer = _baker.fillKnobs.resolveEdgeMaskLayer(*this, sourceInput, args.time, args.view, &maskLayer);
    EffectInstance::RenderActionArgs colourArgs = args;
    std::list<ImagePtr> maskPlanes;
    if (hasMaskLayer) {
        EdgeFillKit::splitEdgeMaskPlanes(maskLayer, args.outputLayers, &colourArgs.outputLayers, &maskPlanes);
    }

    bool fourChannels = false;
    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = colourArgs.outputLayers.begin(); it != colourArgs.outputLayers.end(); ++it) {
        if (it->second && ((int)it->second->getComponentsCount() == kNPlanes) && ((int)PassExec::processedBitsForImage(it->first, kNPlanes, args.processChannels).count() == kNPlanes)) {
            fourChannels = true;
        }
    }
    RectI overlap;
    const bool overlapsExtent = !PassExec::isEmptyRect(extent) && PassExec::intersectRects(args.roi, extent, &overlap) && !PassExec::isEmptyRect(overlap);
    const bool needsFill = fourChannels && (plan.mix != 0.) && overlapsExtent;
    const bool needsMask = !maskPlanes.empty() && overlapsExtent && hasFrame;
    const RectI noExtent(0, 0, 0, 0);
    if (!needsFill && !needsMask) {
        StatusEnum status = colourArgs.outputLayers.empty() ? eStatusOK : runPassesCpu(*this, plan, colourArgs, edgePushPasses(params));
        for (const ImagePtr& dst : maskPlanes) {
            if (status == eStatusOK) {
                status = EdgeFillKit::writeEdgeMaskPlane(dst, args.roi, noExtent, noExtent, nullptr, ImagePtr());
            }
        }

        return status;
    }

    const PassContext context = getPassContext(args.time, args.view, args.mappedScale);
    double erodeX = 0.;
    double erodeY = 0.;
    EdgeFillKit::erodeRadii(params.fill, context.scale, context.pixelAspectRatio, &erodeX, &erodeY);
    std::array<double, 3> luma;
    EdgeFillKit::workingLuma(getApp(), luma.data());

    ImageLayerDesc sourceLayer;
    const bool hasSource = EdgeFillKit::sourceColourLayer(*this, sourceInput, args.time, args.view, &sourceLayer);
    const EffectInstancePtr matteInput = getInput(kEdgePushInputMatte);
    const bool readsMatte = edgeFillMatteReadsInput(params.fill.matte) && matteInput;

    // The effect's hash covers the knobs and the source's; the Matte, the working luma and the
    // scaled erosion are keyed as well, so that no change to what the fill reads finds a stale one.
    std::string extra = std::to_string(matteInput ? matteInput->getRenderHash() : 0) + '|';
    for (double l : luma) {
        extra += exactKey(l);
    }
    extra += exactKey(erodeX) + exactKey(erodeY);
    const std::string key = wholeFrameKey(*this, sourceInput, args.time, args.view, args.mappedScale, extent, hasSource ? sourceLayer.getLayerID() : std::string(), kNPlanes, extra);

    RenderCancellation cancel(this);
    const int nThreads = appPTR->getNCPUsAvailableForEffect();
    const std::function<bool()> waitCancelled = wholeFrameWaitCancelled(*this, cancel);
    const WholeFrameCache::Result filled = _fill.get(key, waitCancelled, [&]() -> WholeFrameCache::Job {
        if (cancel.check()) {
            return WholeFrameCache::Job();
        }
        ImagePtr src;
        if (hasSource) {
            RectI sourceRoI;
            // Mapped to the clip's components, as runPassesCpu() reads the source.
            src = getImage(sourceInput, args.time, args.mappedScale, args.view, NULL, &sourceLayer, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &sourceRoI);
        }
        std::shared_ptr<const EdgeFillMatte> matte;
        if (readsMatte) {
            ImageLayerDesc layer;
            if (resolveInputPlaneForRender(kEdgePushInputMatte, args.time, args.view, &layer, NULL)) {
                RectI roiPixel;
                const ImagePtr image = getImage(kEdgePushInputMatte, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roiPixel);
                matte = EdgeFillMatte::fromImage(image, extent);
            }
        }
        if (cancel.check() || (src && !PassExec::isFloatImage(src))) {
            return WholeFrameCache::Job();
        }

        // The source's planes over the extent, read past its image as black, as the scratch reads it.
        const int width = extent.width();
        const std::size_t n = (std::size_t)width * (std::size_t)extent.height();
        std::shared_ptr<std::vector<float>> source = std::make_shared<std::vector<float>>(n * kNPlanes, 0.f);
        if (src) {
            const Image::ReadAccess access(src.get());
            const RectI bounds = src->getBounds();
            const int srcNComps = (int)src->getComponentsCount();
            float* planes = source->data();
            if (!EdgeFillKit::forEachRow(extent.height(), (std::size_t)width * kNPlanes, nThreads, cancel, [&](int r) {
                    std::vector<float> row((std::size_t)width * kNPlanes);
                    PassExec::readSourceRow(src.get(), &access, bounds, srcNComps, extent.x1, extent.y1 + r, width, kNPlanes, row.data());
                    const std::size_t first = (std::size_t)r * width;
                    for (int i = 0; i < width; ++i) {
                        for (int p = 0; p < kNPlanes; ++p) {
                            planes[(std::size_t)p * n + first + i] = row[(std::size_t)i * kNPlanes + p];
                        }
                    }
                })) {
                return WholeFrameCache::Job();
            }
        }

        const EdgeFillParams fill = params.fill;
        return [source, matte, fill, luma, extent, erodeX, erodeY](const WholeFrameCache::Cancelled& jobCancelled) -> WholeFrameCache::Result {
            RenderCancellation jobCancel(jobCancelled);
            std::shared_ptr<std::vector<float>> result = std::make_shared<std::vector<float>>();
            if (!EdgePushFill::compute(fill, luma.data(), matte.get(), extent, source->data(), erodeX, erodeY, wholeFrameJobThreads(), jobCancel, result.get())) {
                return WholeFrameCache::Result();
            }

            return result;
        };
    });
    if (!filled) {
        return eStatusFailed;
    }

    StatusEnum status = colourArgs.outputLayers.empty() ? eStatusOK : (needsFill ? runPassesCpu(*this, plan, colourArgs, edgePushPasses(params, filled, extent)) : runPassesCpu(*this, plan, colourArgs, edgePushPasses(params)));
    if (!maskPlanes.empty()) {
        RectI valid = noExtent;
        if (!PassExec::intersectRects(sourceFrame, extent, &valid)) {
            valid = noExtent;
        }
        ImagePtr maskSource;
        if (hasSource && needsMask) {
            RectI sourceRoI;
            maskSource = getImage(sourceInput, args.time, args.mappedScale, args.view, NULL, &sourceLayer, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &sourceRoI);
        }
        // The result's first plane is the solid weights over the extent.
        const float* weights = (needsMask && !filled->empty()) ? filled->data() : nullptr;
        for (const ImagePtr& dst : maskPlanes) {
            if (status == eStatusOK) {
                status = EdgeFillKit::writeEdgeMaskPlane(dst, args.roi, valid, extent, weights, maskSource);
            }
        }
    }

    return status;
} // EdgePush::renderOp

NATRON_NAMESPACE_EXIT
