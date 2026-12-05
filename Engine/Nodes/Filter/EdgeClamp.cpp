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

#include "EdgeClamp.h"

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
#include "Engine/Nodes/Filter/EdgeClampMath.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Filter/EdgePushMath.h"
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
    return (sourcePremultiplied && (alpha > EdgeClamp::kAlphaEpsilon)) ? (colour / alpha) : colour;
}

using EdgePushMath::kNoSeed;

} // anonymous namespace

bool
EdgeClampFill::nearestSeeds(const std::vector<float>& weights,
                            int width,
                            int height,
                            std::vector<uint32_t>* seeds,
                            int nThreads,
                            RenderCancellation& cancel)
{
    std::vector<char> flags((std::size_t)width * height);

    if (!EdgeFillKit::forEachRow(height, (std::size_t)width, nThreads, cancel, [&](int y) {
            const std::size_t first = (std::size_t)y * width;
            for (int x = 0; x < width; ++x) {
                flags[first + x] = (weights[first + x] > 0.f) ? 1 : 0;
            }
        })) {
        return false;
    }

    return EdgeFillKit::nearestSeeds(flags, width, height, seeds, nThreads, cancel);
}

namespace {

// fill blurred along its rows, then along the columns of the result, each pixel by the radius its
// distance to its seed gives (EdgeClampMath). A pixel of positive weight is its own seed, at
// distance 0, so it keeps its colour. Each line is one thread's, summed in order.
bool
smoothFill(std::vector<float> fill[3],
           const std::vector<float>& distances,
           int width,
           int height,
           float smoothing,
           int nThreads,
           RenderCancellation& cancel)
{
    const std::size_t n = (std::size_t)width * height;
    const std::size_t taps = (std::size_t)(2 * EdgeClampMath::smoothingTaps(EdgeClampMath::smoothingRadius(smoothing, smoothing)) + 1);
    std::vector<float> rows[3];

    for (int c = 0; c < 3; ++c) {
        rows[c].resize(n);
    }
    if (!EdgeFillKit::forEachRow(height, (std::size_t)width * taps, nThreads, cancel, [&](int y) {
            const std::size_t first = (std::size_t)y * width;
            const float* const in[3] = { fill[0].data() + first, fill[1].data() + first, fill[2].data() + first };
            for (int x = 0; x < width; ++x) {
                float out[3];
                EdgeClampMath::smoothSample(in, 1, width, x, EdgeClampMath::smoothingRadius(smoothing, distances[first + x]), out);
                for (int c = 0; c < 3; ++c) {
                    rows[c][first + x] = out[c];
                }
            }
        })) {
        return false;
    }

    return EdgeFillKit::forEachRow(width, (std::size_t)height * taps, nThreads, cancel, [&](int x) {
        const float* const in[3] = { rows[0].data() + x, rows[1].data() + x, rows[2].data() + x };
        for (int y = 0; y < height; ++y) {
            const std::size_t i = (std::size_t)y * width + x;
            float out[3];
            EdgeClampMath::smoothSample(in, (std::size_t)width, height, y, EdgeClampMath::smoothingRadius(smoothing, distances[i]), out);
            for (int c = 0; c < 3; ++c) {
                fill[c][i] = out[c];
            }
        }
    });
} // smoothFill

// The fill: every pixel takes the straight colour of its nearest seed, a pixel of positive weight,
// then with smoothing the result is blurred more the further a pixel lies from its seed. The
// nearest seed is exact, the lowest index when two are equally near. Each value is computed by one
// thread in a fixed order, so the same weights always give the same fill whatever nThreads. With no
// seed the fill is black.
bool
clampFill(const std::vector<float>& weights,
          const float* source,
          bool sourcePremultiplied,
          int width,
          int height,
          float smoothing,
          std::vector<float> fill[3],
          int nThreads,
          RenderCancellation& cancel)
{
    const std::size_t n = (std::size_t)width * height;
    const float* alpha = source + (std::size_t)kAlphaPlane * n;
    std::vector<uint32_t> seeds;

    if (!EdgeClampFill::nearestSeeds(weights, width, height, &seeds, nThreads, cancel)) {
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
                const int64_t dx = (int64_t)(s % (uint32_t)width) - (int64_t)(i % (std::size_t)width);
                const int64_t dy = (int64_t)(s / (uint32_t)width) - y;
                distances[i] = std::sqrt((float)(dx * dx + dy * dy));
                for (int p = 0; p < kAlphaPlane; ++p) {
                    fill[p][i] = straightColour(source[(std::size_t)p * n + s], alpha[s], sourcePremultiplied);
                }
            }
        })) {
        return false;
    }

    return !(smoothing > 0.f) || smoothFill(fill, distances, width, height, smoothing, nThreads, cancel);
} // clampFill

// The output rows: w * straight + (1 - w) * fill, times the source's alpha with premultiplyOutput;
// the source's alpha is kept. fill is the whole extent's (EdgeClampFill::compute()); without it, or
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
edgeClampPasses(const EdgeClampParams& params,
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
    PassList list = edgeClampPasses(EdgeClampParams());
    Pass halo = Pass::gather(EdgeFillKit::kWholeExtentHalo, EdgeFillKit::kWholeExtentHalo, false /*perPlane*/, std::function<PassRowFn(const PassScratch&)>());

    halo.growX = 0;
    halo.growY = 0;
    list.passes.push_back(std::move(halo));

    return list;
}

#ifdef NATRON_HAVE_GPU
// Mirrors EdgeClampParams in Kernels/edgeclamp.slang.
struct EdgeClampGpuParams {
    int32_t extX1 = 0;
    int32_t extY1 = 0;
    uint32_t extWidth = 0;
    uint32_t extHeight = 0;
    uint32_t inWidth = 0;
    uint32_t inHeight = 0;
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    float smoothing = 0.f;
    uint32_t bandFirstRow = 0;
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
static_assert(sizeof(EdgeClampGpuParams) == 96);

// Mirrored in Kernels/edgeclamp.slang.
const uint32_t kGpuFlagSourcePremultiplied = 1;
const uint32_t kGpuFlagPremultiplyOutput = 2;
const uint32_t kGpuFlagFill = 4;

// The rows of a workgroup of the smoothing kernels: bands are whole workgroups.
const uint32_t kSmoothRowsPerWorkgroup = 8;

// The device's integer arithmetic is 32 bits: the exact nearest-seed search's squared distances
// and the envelope's cross-multiplied terms must fit in an int, which bounds a side; a larger
// extent renders on the CPU.
const int kGpuMaxSide = 32767;
static_assert(2LL * (kGpuMaxSide - 1) * (kGpuMaxSide - 1) + 2LL * (kGpuMaxSide - 1) <= INT32_MAX, "kGpuMaxSide overflows the device's 32-bit integers");

// Every kernel of Kernels/edgeclamp.slang binds these, in this order.
struct EdgeClampGpuBuffers {
    const gpu::GpuBuffer* source = nullptr;
    const gpu::GpuBuffer* weights = nullptr;
    const gpu::GpuBuffer* in = nullptr;
    const gpu::GpuBuffer* flags = nullptr;
    const gpu::GpuBuffer* out = nullptr;
};

bool
dispatchEdgeClamp(gpu::GpuRecordContext& ctx,
                  gpu::GpuKernelId kernel,
                  const EdgeClampGpuBuffers& b,
                  const EdgeClampGpuParams& p,
                  uint32_t width,
                  uint32_t height)
{
    if (!width || !height) {
        return true;
    }

    return (bool)ctx.dispatch(kernel, { b.source, b.weights, b.in, b.flags, b.out }, p, { width, height, 1 });
}

// Records renderOp()'s colour output into io.filtered over io.output: EdgeFillKit's weights over
// the whole extent, io.domain, which the pass list's halo makes it; the nearest-seed fill and its
// smoothing, kept on the device; and the composite with the source. With fewer than the four channels processed,
// or no output within the extent, the source passes through, as the CPU passes leave it.
StatusEnum
recordEdgeClampGpu(const PassGpuIO& io,
                   const EdgeFillParams& fill,
                   const std::array<double, 3>& luma,
                   double erodeX,
                   double erodeY,
                   double smoothingPixels,
                   bool matteConnected)
{
    gpu::GpuRecordContext& ctx = io.context;
    const RectI& extent = io.domain;
    RectI overlap;
    const bool fills = (io.nComps == kNPlanes) && io.channels.all() && !PassExec::isEmptyRect(extent) && PassExec::intersectRects(io.output, extent, &overlap) && !PassExec::isEmptyRect(overlap);

    EdgeClampGpuParams p;
    const float smoothing = EdgeClampMath::boundedSmoothing(smoothingPixels, fills ? extent.width() : 0, fills ? extent.height() : 0);
    p.smoothing = smoothing;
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

    EdgeClampGpuBuffers b;
    b.source = hasSource ? io.source.buffer : flags;
    b.weights = flags;
    b.in = flags;
    b.flags = flags;
    b.out = io.filtered.buffer;
    if (!fills) {
        p.outWidth = (uint32_t)io.output.width();
        p.outHeight = (uint32_t)io.output.height();

        return dispatchEdgeClamp(ctx, gpu::GpuKernelId::edgeclamp_composite, b, p, p.outWidth, p.outHeight) ? eStatusOK : eStatusFailed;
    }

    const uint64_t pixels = (uint64_t)extent.width() * (uint64_t)extent.height();
    if ((pixels * EdgeClampFill::kGpuBufferFloats > UINT32_MAX) || (extent.width() > kGpuMaxSide) || (extent.height() > kGpuMaxSide)) {
        return eStatusFailed;
    }
    gpu::GpuBuffer* weights = nullptr;
    if (!ctx.scratch((VkDeviceSize)pixels * sizeof(float), weights) || !weights) {
        return eStatusFailed;
    }
    const GpuImageView matte = (kEdgeClampInputMatte < (int)io.inputs.size()) ? io.inputs[kEdgeClampInputMatte] : GpuImageView();
    if (!EdgeFillKit::recordWeightsGpu(ctx, fill, luma.data(), extent, io.source, kAlphaPlane, matte, *weights, erodeX, erodeY, matteConnected)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();

    gpu::GpuBuffer* buffers[2] = { nullptr, nullptr };
    for (gpu::GpuBuffer*& buffer : buffers) {
        if (!ctx.scratch((VkDeviceSize)pixels * EdgeClampFill::kGpuBufferFloats * sizeof(float), buffer) || !buffer) {
            return eStatusFailed;
        }
    }

    p.inWidth = p.extWidth;
    p.inHeight = p.extHeight;
    p.outWidth = p.extWidth;
    p.outHeight = p.extHeight;
    b.weights = weights;

    // Each step reads the buffer the last one wrote: the seeds of each column, the nearest seed of
    // each pixel, then the colours with their distances, and with smoothing their blur along the
    // rows and then the columns; cur is the one the next step reads. The seed steps run one thread a
    // line, so they dispatch one thread along x for each row or column.
    int cur = 0;
    const auto step = [&](gpu::GpuKernelId kernel, uint32_t width, uint32_t height) {
        b.in = buffers[cur];
        b.out = buffers[1 - cur];
        if (!dispatchEdgeClamp(ctx, kernel, b, p, width, height)) {
            return false;
        }
        ctx.computeBarrier();
        cur = 1 - cur;

        return true;
    };

    // A smoothing pass reads up to 2 * taps + 1 values a pixel and the smoothing has no maximum, so a
    // pass runs as bands of whole workgroup rows, each sized to hold about batchWork() of those reads,
    // which an abort can fall between. A pixel's blur reads only the buffer the pass reads, so
    // banding does not change a result.
    const uint64_t tapsPerPixel = (uint64_t)std::min<int64_t>(2LL * EdgeClampMath::smoothingTaps(EdgeClampMath::smoothingRadius(smoothing, smoothing)) + 1, (int64_t)std::max(p.extWidth, p.extHeight));
    const auto bandedStep = [&](gpu::GpuKernelId kernel) {
        const uint64_t fitting = std::min<uint64_t>(ctx.batchWork() / std::max<uint64_t>((uint64_t)p.extWidth * tapsPerPixel, 1), p.extHeight);
        const uint32_t bandRows = std::max((uint32_t)fitting / kSmoothRowsPerWorkgroup, 1u) * kSmoothRowsPerWorkgroup;
        b.in = buffers[cur];
        b.out = buffers[1 - cur];
        for (uint32_t first = 0; first < p.extHeight; first += bandRows) {
            const uint32_t rows = std::min(bandRows, p.extHeight - first);
            EdgeClampGpuParams band = p;
            band.bandFirstRow = first;
            if (!dispatchEdgeClamp(ctx, kernel, b, band, p.extWidth, rows)) {
                return false;
            }
            ctx.computeBarrier();
            if (!ctx.chargeWork((uint64_t)p.extWidth * rows * tapsPerPixel)) {
                return false;
            }
        }
        cur = 1 - cur;

        return true;
    };

    b.in = flags;
    b.out = buffers[0];
    if (!dispatchEdgeClamp(ctx, gpu::GpuKernelId::edgeclamp_seed_cols, b, p, p.extWidth, 1)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();
    if (!step(gpu::GpuKernelId::edgeclamp_seed_rows, p.extHeight, 1) || !step(gpu::GpuKernelId::edgeclamp_resolve, p.extWidth, p.extHeight)) {
        return eStatusFailed;
    }
    if ((smoothing > 0.f) && (!bandedStep(gpu::GpuKernelId::edgeclamp_smooth_rows) || !bandedStep(gpu::GpuKernelId::edgeclamp_smooth_cols))) {
        return eStatusFailed;
    }

    EdgeClampGpuParams composite = p;
    composite.flags |= kGpuFlagFill;
    composite.outWidth = (uint32_t)io.output.width();
    composite.outHeight = (uint32_t)io.output.height();
    b.in = buffers[cur];
    b.out = io.filtered.buffer;

    return dispatchEdgeClamp(ctx, gpu::GpuKernelId::edgeclamp_composite, b, composite, composite.outWidth, composite.outHeight) ? eStatusOK : eStatusFailed;
} // recordEdgeClampGpu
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
EdgeClampFill::compute(const EdgeFillParams& params,
                       const double luma[3],
                       const EdgeFillMatte* matte,
                       const RectI& extent,
                       const float* source,
                       double erodeX,
                       double erodeY,
                       double smoothing,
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
    if (!clampFill(weights, source, params.sourcePremultiplied, width, height, EdgeClampMath::boundedSmoothing(smoothing, width, height), fill, nThreads, cancel)) {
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
} // EdgeClampFill::compute

void
EdgeClampOp::createKnobs(KnobHolder* holder,
                         const KnobPagePtr& page)
{
    this->holder = holder;
    fillKnobs.createMatteKnobs(holder, page);

    KnobDoublePtr smoothingKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Smoothing"));
    smoothingKnob->setName(kEdgeClampParamSmoothing);
    smoothingKnob->setValueRole(eValueRoleSize);
    smoothingKnob->setHintToolTip(EffectInstance::tr("Blurs the fill to hide the seams where the colours of two parts of the edge meet. A pixel at distance d from its nearest solid pixel is blurred with a radius of the smaller of Smoothing and d, divided by the square root of 2, so that the fill stays sharp next to the matte and softens away from it; the solid pixels keep their colour. The size follows the render scale. 0 is a hard clamp to the edge."));
    smoothingKnob->setSpatial(true);
    smoothingKnob->setMinimum(0.);
    smoothingKnob->setDisplayMinimum(0.);
    smoothingKnob->setDisplayMaximum(100.);
    smoothingKnob->setIncrement(0.1);
    smoothingKnob->setDecimals(1);
    smoothingKnob->setDefaultValue(0.);
    page->addKnob(smoothingKnob);
    smoothing = smoothingKnob;

    fillKnobs.createFillExtentKnob(holder, page);
    fillKnobs.createOutputKnobs(holder, page);
}

void
EdgeClampOp::bindKnobs(const KnobHolder* holder)
{
    this->holder = holder;
    fillKnobs.bind(holder);
    smoothing = holder->getKnobByNameAndType<KnobDouble>(kEdgeClampParamSmoothing);
}

EdgeClampOp::Params
EdgeClampOp::bake(const KnobReader& reader) const
{
    Params params;

    params.fill = fillKnobs.read(reader);
    params.smoothing = std::max((double)reader.value(smoothing), 0.);

    return params;
}

bool
EdgeClampOp::isIdentity(const Params& /*params*/,
                        const PassContext& /*context*/) const
{
    return false;
}

PassList
EdgeClampOp::passes(const Params& params,
                    const PassContext& context) const
{
    PassList list = wholeExtentList();

    list.passes.front() = edgeClampPasses(params).passes.front();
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

        return effect && EdgeFillKit::fillExtentPixels(*effect, query.time, query.view, query.mappedScale, &extent) && (extent.width() <= kGpuMaxSide) && (extent.height() <= kGpuMaxSide) && wholeFrameFitsGpu(extent, EdgeClampFill::kGpuBufferFloats, query.maxScratchBytes);
    };
    const EdgeFillParams fill = params.fill;
    const double smoothing = EdgeClamp::smoothingPixels(params, context.scale);
    // Whether the Matte input is connected, which a view with no pixels cannot tell from a missing one.
    const EffectInstance* matteEffect = dynamic_cast<const EffectInstance*>(node);
    const bool matteConnected = matteEffect && (matteEffect->getInput(kEdgeClampInputMatte) != nullptr);
    list.gpu = [fill, luma, erodeX, erodeY, smoothing, matteConnected](const PassGpuIO& io) {
        return recordEdgeClampGpu(io, fill, luma, erodeX, erodeY, smoothing, matteConnected);
    };
#else
    Q_UNUSED(context);
#endif

    return list;
}

std::optional<GpuWeight>
EdgeClampOp::gpuWeight(const Params& /*params*/,
                       const PassContext& /*context*/) const
{
    return GpuWeight::filter(kGpuFilterWeightCap);
}

EdgeClamp::EdgeClamp(NodePtr node)
    : ImageNode<EdgeClampOp>(node)
    , _fill(kEdgeClampFillCache, kFillCacheCapacity)
{
    _fill.setOnAbandonedResult(wholeFrameRerenderViewers(this));
}

void
EdgeClamp::purgeCaches()
{
    _fill.clear();
}

EdgeClamp::~EdgeClamp()
{
}

void
EdgeClamp::initializeKnobs()
{
    ImageNode<EdgeClampOp>::initializeKnobs();
    _baker.bindKnobs(this);
    NodePtr node = getNode();
    const KnobLayerSelectPtr maskLayer = _baker.fillKnobs.edgeMaskLayer.lock();
    if (node && maskLayer) {
        node->declareLayerKnob(maskLayer, -1, LayerKnobSpec::eRoleTarget);
    }
}

void
EdgeClamp::addProducedPlanes(double time,
                             ViewIdx view,
                             std::list<ImageLayerDesc>* planes)
{
    ImageLayerDesc layer;

    if (_baker.fillKnobs.resolveEdgeMaskLayer(*this, getSourceInput(), time, view, &layer)) {
        planes->push_back(layer);
    }
}

void
EdgeClamp::getRegionsOfInterest(double time,
                                const RenderScale& scale,
                                const RectD& outputRoD,
                                const RectD& renderWindow,
                                ViewIdx view,
                                RoIMap* ret)
{
    ImageNode<EdgeClampOp>::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    const EdgeClampParams params = _baker.bake(KnobReader(time, view));
    EdgeFillKit::wholeExtentRegionsOfInterest(*this, getSourceInput(), kEdgeClampInputMatte, edgeFillMatteReadsInput(params.fill.matte), outputRoD, renderWindow, ret);
}

bool
EdgeClamp::opPassesInputLayer(int inputNb,
                              const ImageLayerDesc& plane,
                              double time,
                              ViewIdx view,
                              ImageLayerDesc* layer) const
{
    if (inputNb != kEdgeClampInputMatte) {
        *layer = plane;

        return true;
    }

    // Resolving only reads knobs and the inputs' layers.
    return const_cast<EdgeClamp*>(this)->resolveInputPlaneForRender(kEdgeClampInputMatte, time, view, layer, NULL);
}

RectI
EdgeClamp::opPassesInputRoI(int inputNb,
                            double /*time*/,
                            ViewIdx /*view*/,
                            const RectI& outputRect,
                            const RenderScale& /*scale*/) const
{
    if (inputNb != kEdgeClampInputMatte) {
        return outputRect;
    }

    return EdgeFillKit::wholeExtentInputRoI(outputRect);
}

double
EdgeClamp::smoothingPixels(const EdgeClampParams& params,
                           const RenderScale& scale)
{
    return params.smoothing * scale.toOfxPointD().x;
}

bool
EdgeClamp::clipRegionOfDefinition(double time,
                                  const RenderScale& scale,
                                  ViewIdx view,
                                  const EffectInstancePtr& /*source*/,
                                  const RectI& /*srcRoD*/,
                                  RectI* rod)
{
    const EdgeClampParams params = _baker.bake(KnobReader(time, view));

    return EdgeFillKit::joinFillExtent(*this, params.fill.fillExtent, scale, rod);
}

StatusEnum
EdgeClamp::renderOp(const RenderActionArgs& args,
                    const StagePlan& plan)
{
    const int sourceInput = plan.sourceInput;
    RectI sourceFrame;
    const bool hasFrame = wholeFramePixels(*this, sourceInput, args.time, args.view, args.mappedScale, &sourceFrame);
    if (!hasFrame && wholeFrameSourceIsInfinite(*this, sourceInput, args.time, args.view)) {
        return eStatusFailed;
    }

    const EdgeClampParams params = _baker.bake(KnobReader(args.time, args.view));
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
        StatusEnum status = colourArgs.outputLayers.empty() ? eStatusOK : runPassesCpu(*this, plan, colourArgs, edgeClampPasses(params));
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
    const EffectInstancePtr matteInput = getInput(kEdgeClampInputMatte);
    const bool readsMatte = edgeFillMatteReadsInput(params.fill.matte) && matteInput;

    // The effect's hash covers the knobs and the source's; the Matte, the working luma and the
    // scaled erosion are keyed as well, so that no change to what the fill reads finds a stale one.
    std::string extra = std::to_string(matteInput ? matteInput->getRenderHash() : 0) + '|';
    for (double l : luma) {
        extra += exactKey(l);
    }
    const double smoothing = smoothingPixels(params, context.scale);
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
            if (resolveInputPlaneForRender(kEdgeClampInputMatte, args.time, args.view, &layer, NULL)) {
                RectI roiPixel;
                const ImagePtr image = getImage(kEdgeClampInputMatte, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roiPixel);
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
        return [source, matte, fill, luma, extent, erodeX, erodeY, smoothing](const WholeFrameCache::Cancelled& jobCancelled) -> WholeFrameCache::Result {
            RenderCancellation jobCancel(jobCancelled);
            std::shared_ptr<std::vector<float>> result = std::make_shared<std::vector<float>>();
            if (!EdgeClampFill::compute(fill, luma.data(), matte.get(), extent, source->data(), erodeX, erodeY, smoothing, wholeFrameJobThreads(), jobCancel, result.get())) {
                return WholeFrameCache::Result();
            }

            return result;
        };
    });
    if (!filled) {
        return eStatusFailed;
    }

    StatusEnum status = colourArgs.outputLayers.empty() ? eStatusOK : (needsFill ? runPassesCpu(*this, plan, colourArgs, edgeClampPasses(params, filled, extent)) : runPassesCpu(*this, plan, colourArgs, edgeClampPasses(params)));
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
} // EdgeClamp::renderOp

NATRON_NAMESPACE_EXIT
