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
#include <atomic>
#include <cmath>
#include <cstddef>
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
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/BloomKernels.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/WholeFrame.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"

#ifdef NATRON_HAVE_GPU
#include <cstdint>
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

// Larger than any extent, so that the scratch, clipped to the region of definition, is all of it.
const int kWholeExtentHalo = 1 << 24;

// A level halves its axes until one pixel is left, which no int extent takes this many levels for.
const int kMaxLevels = 40;

// Each result holds four floats a pixel, the size of the whole RGBA extent, so fewer are kept than
// WholeFrameCache's default sized for one plane; two still cover a viewer and a second render.
const std::size_t kFillCacheCapacity = 2;

// One level of the pyramid: three colour planes, premultiplied by the weight, and the weight.
struct Level {
    int width = 0;
    int height = 0;
    std::vector<float> planes[kNPlanes];

    void resize(int w,
                int h)
    {
        width = w;
        height = h;
        for (std::vector<float>& plane : planes) {
            plane.assign((std::size_t)w * h, 0.f);
        }
    }
};

int
halved(int n)
{
    return (n > 1) ? ((n + 1) / 2) : 1;
}

// Sample j of a line of n halved: samples 2j - 1 to 2j + 2, zero past its ends, under the
// [1 3 3 1] / 8 kernel; a line of one sample is kept as it is.
float
downSample(const float* in,
           std::ptrdiff_t stride,
           int n,
           int j)
{
    if (n <= 1) {
        return in[0];
    }
    float v = 0.f;
    for (int t = 0; t < 4; ++t) {
        const int k = 2 * j - 1 + t;
        if ((k >= 0) && (k < n)) {
            v += BloomKernels::kDown[t] * in[k * stride];
        }
    }

    return v;
}

// The rows are halved first, then the columns of the halved rows, each output row by one thread.
bool
downsample(const Level& in,
           Level* out,
           int nThreads,
           RenderCancellation& cancel)
{
    const int w = halved(in.width);
    const int h = halved(in.height);
    std::vector<float> rows((std::size_t)w * in.height);

    out->resize(w, h);
    for (int p = 0; p < kNPlanes; ++p) {
        const float* src = in.planes[p].data();
        if (!EdgeFillKit::forEachRow(in.height, (std::size_t)in.width, nThreads, cancel, [&](int y) {
                const float* line = src + (std::size_t)y * in.width;
                float* dst = rows.data() + (std::size_t)y * w;
                for (int x = 0; x < w; ++x) {
                    dst[x] = downSample(line, 1, in.width, x);
                }
            })) {
            return false;
        }
        float* dst = out->planes[p].data();
        if (!EdgeFillKit::forEachRow(h, (std::size_t)w * 4, nThreads, cancel, [&](int j) {
                float* line = dst + (std::size_t)j * w;
                for (int x = 0; x < w; ++x) {
                    line[x] = downSample(rows.data() + x, w, in.height, j);
                }
            })) {
            return false;
        }
    }

    return true;
}

// The taps of each of the n samples of a line upsampled from a line of m by factor, their indices
// held to [0, m).
std::vector<BloomKernels::Taps>
upLineTaps(int n,
           int m)
{
    const int factor = (n > 1) ? 2 : 1;
    std::vector<BloomKernels::Taps> taps((std::size_t)n);

    for (int x = 0; x < n; ++x) {
        BloomKernels::Taps t = BloomKernels::upTaps(factor, x);
        if (t.n == 1) {
            t.i0 = std::min(std::max(t.i0, 0), m - 1);
        }
        taps[(std::size_t)x] = t;
    }

    return taps;
}

float
upSample(const BloomKernels::Taps& t,
         const float* in,
         std::ptrdiff_t stride,
         int m)
{
    if (t.n == 1) {
        return in[t.i0 * stride];
    }
    float v = 0.f;
    for (int k = 0; k < t.n; ++k) {
        const int i = std::min(std::max(t.i0 + k, 0), m - 1);
        v += t.w[k] * in[i * stride];
    }

    return v;
}

// coarse upsampled bicubically to width by height, the size of the level coarse was halved from:
// the rows first, then the columns of the upsampled rows, each output row by one thread.
bool
upsample(const Level& coarse,
         int width,
         int height,
         Level* out,
         int nThreads,
         RenderCancellation& cancel)
{
    const std::vector<BloomKernels::Taps> tapsX = upLineTaps(width, coarse.width);
    const std::vector<BloomKernels::Taps> tapsY = upLineTaps(height, coarse.height);
    std::vector<float> rows((std::size_t)width * coarse.height);

    out->resize(width, height);
    for (int p = 0; p < kNPlanes; ++p) {
        const float* src = coarse.planes[p].data();
        if (!EdgeFillKit::forEachRow(coarse.height, (std::size_t)width * 4, nThreads, cancel, [&](int y) {
                const float* line = src + (std::size_t)y * coarse.width;
                float* dst = rows.data() + (std::size_t)y * width;
                for (int x = 0; x < width; ++x) {
                    dst[x] = upSample(tapsX[(std::size_t)x], line, 1, coarse.width);
                }
            })) {
            return false;
        }
        float* dst = out->planes[p].data();
        if (!EdgeFillKit::forEachRow(height, (std::size_t)width * 4, nThreads, cancel, [&](int y) {
                const BloomKernels::Taps& t = tapsY[(std::size_t)y];
                float* line = dst + (std::size_t)y * width;
                for (int x = 0; x < width; ++x) {
                    line[x] = upSample(t, rows.data() + x, width, coarse.height);
                }
            })) {
            return false;
        }
    }

    return true;
}

// Whether level has a pixel of no weight; false, as when it has none, once cancel is set.
bool
hasEmptyPixel(const Level& level,
              int nThreads,
              RenderCancellation& cancel)
{
    const float* w = level.planes[kAlphaPlane].data();
    std::atomic<bool> found(false);

    if (!EdgeFillKit::forEachRow(level.height, (std::size_t)level.width, nThreads, cancel, [&](int y) {
            if (found.load(std::memory_order_relaxed)) {
                return;
            }
            const float* line = w + (std::size_t)y * level.width;
            if (std::any_of(line, line + level.width, [](float v) { return !(v > 0.f); })) {
                found.store(true, std::memory_order_relaxed);
            }
        })) {
        return false;
    }

    return found.load();
}

// The colour planes of level divided by its weight, zero where that is not positive.
bool
normalise(Level* level,
          int nThreads,
          RenderCancellation& cancel)
{
    const int width = level->width;

    return EdgeFillKit::forEachRow(level->height, (std::size_t)width * kNPlanes, nThreads, cancel, [&](int y) {
        float* w = level->planes[kAlphaPlane].data();
        const std::size_t end = (std::size_t)(y + 1) * width;
        for (std::size_t i = (std::size_t)y * width; i < end; ++i) {
            const bool solid = (w[i] > 0.f);
            for (int p = 0; p < kAlphaPlane; ++p) {
                float& c = level->planes[p][i];
                c = solid ? (c / w[i]) : 0.f;
            }
            w[i] = solid ? 1.f : 0.f;
        }
    });
}

// The push-pull fill of base, whose colour is premultiplied by its weight, in its colour planes.
// Each value is computed by one thread in a fixed order, so the same base always gives the same
// fill whatever nThreads.
bool
pushPull(Level&& base,
         std::vector<float> fill[3],
         int nThreads,
         RenderCancellation& cancel)
{
    std::vector<Level> levels;

    levels.push_back(std::move(base));
    while (((int)levels.size() < kMaxLevels) && ((levels.back().width > 1) || (levels.back().height > 1))) {
        if (levels.size() > 1) {
            const bool empty = hasEmptyPixel(levels.back(), nThreads, cancel);
            if (cancel.check()) {
                return false;
            }
            if (!empty) {
                break;
            }
        }
        Level next;
        if (!downsample(levels.back(), &next, nThreads, cancel)) {
            return false;
        }
        levels.push_back(std::move(next));
    }

    Level merged = std::move(levels.back());
    if (!normalise(&merged, nThreads, cancel)) {
        return false;
    }
    for (std::size_t k = levels.size() - 1; k-- > 1;) {
        Level& level = levels[k];
        Level up;
        if (!upsample(merged, level.width, level.height, &up, nThreads, cancel)) {
            return false;
        }
        const int width = level.width;
        if (!EdgeFillKit::forEachRow(level.height, (std::size_t)width * kNPlanes, nThreads, cancel, [&](int y) {
                const std::vector<float>& w = level.planes[kAlphaPlane];
                const std::size_t end = (std::size_t)(y + 1) * width;
                for (std::size_t i = (std::size_t)y * width; i < end; ++i) {
                    const float t = 1.f - w[i];
                    for (int p = 0; p < kNPlanes; ++p) {
                        level.planes[p][i] += up.planes[p][i] * t;
                    }
                }
            })) {
            return false;
        }
        merged = std::move(level);
    }
    if (levels.size() > 1) {
        Level up;
        if (!upsample(merged, levels[0].width, levels[0].height, &up, nThreads, cancel)) {
            return false;
        }
        merged = std::move(up);
        if (!normalise(&merged, nThreads, cancel)) {
            return false;
        }
    }
    for (int p = 0; p < kAlphaPlane; ++p) {
        fill[p] = std::move(merged.planes[p]);
    }

    return true;
} // pushPull

float
straightColour(float colour,
               float alpha,
               bool sourcePremultiplied)
{
    return (sourcePremultiplied && (alpha > EdgePush::kAlphaEpsilon)) ? (colour / alpha) : colour;
}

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
    Pass halo = Pass::gather(kWholeExtentHalo, kWholeExtentHalo, false /*perPlane*/, std::function<PassRowFn(const PassScratch&)>());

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
    uint32_t level = 0;
    uint32_t lastLevel = 0;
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
const uint32_t kGpuFlagDirect = 8;

bool
gpuViewHasPixels(const GpuImageView& view)
{
    return view.buffer && !PassExec::isEmptyRect(view.bounds) && (view.nComps >= 1) && (view.rowStrideFloats >= view.bounds.width() * view.nComps);
}

// The float index of view's first pixel, or false when the view exceeds the kernels' 32-bit
// indices.
bool
gpuViewFirstIndex(const GpuImageView& view,
                  uint32_t* out)
{
    const uint64_t base = view.byteOffset / sizeof(float);
    const uint64_t end = base + (uint64_t)view.bounds.height() * (uint64_t)view.rowStrideFloats;

    if (end > UINT32_MAX) {
        return false;
    }
    *out = (uint32_t)base;

    return true;
}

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
// the whole extent, io.domain, which the pass list's halo makes it; the push-pull, its levels kept
// on the device; and the composite with the source. With fewer than the four channels processed,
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
    const bool hasSource = gpuViewHasPixels(io.source);
    if (hasSource) {
        if (!gpuViewFirstIndex(io.source, &p.srcOffset)) {
            return eStatusFailed;
        }
        p.srcX1 = io.source.bounds.x1;
        p.srcY1 = io.source.bounds.y1;
        p.srcX2 = io.source.bounds.x2;
        p.srcY2 = io.source.bounds.y2;
        p.srcStride = (uint32_t)io.source.rowStrideFloats;
        p.srcChannels = (uint32_t)io.source.nComps;
    }
    if (!gpuViewHasPixels(io.filtered) || !io.filtered.bounds.contains(io.output) || PassExec::isEmptyRect(io.output)) {
        return eStatusFailed;
    }
    const uint64_t dstFirst = io.filtered.byteOffset / sizeof(float) + (uint64_t)(io.output.y1 - io.filtered.bounds.y1) * (uint64_t)io.filtered.rowStrideFloats + (uint64_t)(io.output.x1 - io.filtered.bounds.x1) * (uint64_t)io.filtered.nComps;
    uint32_t dstBase = 0;
    if (!gpuViewFirstIndex(io.filtered, &dstBase) || (dstFirst > UINT32_MAX)) {
        return eStatusFailed;
    }
    p.dstOffset = (uint32_t)dstFirst;
    p.dstStride = (uint32_t)io.filtered.rowStrideFloats;
    p.dstChannels = (uint32_t)io.filtered.nComps;
    p.outX1 = io.output.x1;
    p.outY1 = io.output.y1;

    // The level sizes, halved down to one pixel as pushPull() halves them at most.
    std::vector<std::pair<int, int>> sizes;
    if (fills) {
        sizes.push_back(std::make_pair(extent.width(), extent.height()));
        while (((int)sizes.size() < kMaxLevels) && ((sizes.back().first > 1) || (sizes.back().second > 1))) {
            sizes.push_back(std::make_pair(halved(sizes.back().first), halved(sizes.back().second)));
        }
    }
    const int lastLevel = fills ? (int)sizes.size() - 1 : 0;

    gpu::GpuBuffer* flags = nullptr;
    const std::vector<uint32_t> noFlags((std::size_t)lastLevel + 1, 0u);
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

    std::vector<gpu::GpuBuffer*> levels(sizes.size(), nullptr);
    uint64_t tempPixels = 1;
    for (std::size_t k = 0; k < sizes.size(); ++k) {
        const uint64_t levelPixels = (uint64_t)sizes[k].first * (uint64_t)sizes[k].second;
        if (!ctx.scratch((VkDeviceSize)levelPixels * kNPlanes * sizeof(float), levels[k]) || !levels[k]) {
            return eStatusFailed;
        }
        if (k + 1 < sizes.size()) {
            tempPixels = std::max(tempPixels, (uint64_t)halved(sizes[k].first) * (uint64_t)sizes[k].second);
            tempPixels = std::max(tempPixels, (uint64_t)sizes[k].first * (uint64_t)sizes[k + 1].second);
        }
    }
    gpu::GpuBuffer* temp = nullptr;
    if (!ctx.scratch((VkDeviceSize)tempPixels * kNPlanes * sizeof(float), temp) || !temp) {
        return eStatusFailed;
    }

    p.lastLevel = (uint32_t)lastLevel;
    b.weights = weights;
    b.out = levels[0];
    if (!dispatchEdgePush(ctx, gpu::GpuKernelId::edgepush_base, b, p, p.extWidth, p.extHeight)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();

    for (int k = 0; k < lastLevel; ++k) {
        const std::pair<int, int>& from = sizes[(std::size_t)k];
        const std::pair<int, int>& to = sizes[(std::size_t)k + 1];
        EdgePushGpuParams rows = p;
        rows.inWidth = (uint32_t)from.first;
        rows.inHeight = (uint32_t)from.second;
        rows.outWidth = (uint32_t)to.first;
        rows.outHeight = (uint32_t)from.second;
        b.in = levels[(std::size_t)k];
        b.out = temp;
        if (!dispatchEdgePush(ctx, gpu::GpuKernelId::edgepush_down_rows, b, rows, rows.outWidth, rows.outHeight)) {
            return eStatusFailed;
        }
        ctx.computeBarrier();
        EdgePushGpuParams cols = p;
        cols.inWidth = (uint32_t)to.first;
        cols.inHeight = (uint32_t)from.second;
        cols.outWidth = (uint32_t)to.first;
        cols.outHeight = (uint32_t)to.second;
        cols.level = (uint32_t)k + 1;
        b.in = temp;
        b.out = levels[(std::size_t)k + 1];
        if (!dispatchEdgePush(ctx, gpu::GpuKernelId::edgepush_down_cols, b, cols, cols.outWidth, cols.outHeight)) {
            return eStatusFailed;
        }
        ctx.computeBarrier();
    }

    // Level k + 1 upsampled to level k's width, into temp; for k from lastLevel - 1 down to 1 then
    // merged into level k, and for k = 0 left for the composite. The kernels skip the levels past
    // the one the CPU stops halving at.
    for (int k = lastLevel - 1; k >= 0; --k) {
        const std::pair<int, int>& fine = sizes[(std::size_t)k];
        const std::pair<int, int>& coarse = sizes[(std::size_t)k + 1];
        EdgePushGpuParams rows = p;
        rows.inWidth = (uint32_t)coarse.first;
        rows.inHeight = (uint32_t)coarse.second;
        rows.outWidth = (uint32_t)fine.first;
        rows.outHeight = (uint32_t)coarse.second;
        rows.level = (uint32_t)k + 1;
        b.in = levels[(std::size_t)k + 1];
        b.out = temp;
        if (!dispatchEdgePush(ctx, gpu::GpuKernelId::edgepush_up_rows, b, rows, rows.outWidth, rows.outHeight)) {
            return eStatusFailed;
        }
        ctx.computeBarrier();
        if (k == 0) {
            break;
        }
        EdgePushGpuParams merge = p;
        merge.inWidth = (uint32_t)fine.first;
        merge.inHeight = (uint32_t)coarse.second;
        merge.outWidth = (uint32_t)fine.first;
        merge.outHeight = (uint32_t)fine.second;
        merge.level = (uint32_t)k;
        b.in = temp;
        b.out = levels[(std::size_t)k];
        if (!dispatchEdgePush(ctx, gpu::GpuKernelId::edgepush_up_merge, b, merge, merge.outWidth, merge.outHeight)) {
            return eStatusFailed;
        }
        ctx.computeBarrier();
    }

    EdgePushGpuParams composite = p;
    composite.flags |= kGpuFlagFill;
    if (lastLevel == 0) {
        composite.flags |= kGpuFlagDirect;
        composite.inWidth = (uint32_t)sizes[0].first;
        composite.inHeight = (uint32_t)sizes[0].second;
        b.in = levels[0];
    } else {
        composite.inWidth = (uint32_t)sizes[0].first;
        composite.inHeight = (uint32_t)sizes[1].second;
        b.in = temp;
    }
    composite.outWidth = (uint32_t)io.output.width();
    composite.outHeight = (uint32_t)io.output.height();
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

// Writes the edge mask, alpha * (1 - w), to every channel of dst over roi: 0 outside the window the
// source and the fill extent share, and everywhere without a fill or a source.
StatusEnum
writeEdgeMaskPlane(const ImagePtr& dst,
                   const RectI& roi,
                   const RectI& valid,
                   const RectI& extent,
                   const WholeFrameCache::Result& filled,
                   const ImagePtr& src)
{
    if (!PassExec::isFloatImage(dst) || !PassExec::isFloatImage(src)) {
        return eStatusFailed;
    }
    RectI area;
    if (!PassExec::intersectRects(roi, dst->getBounds(), &area) || PassExec::isEmptyRect(area)) {
        return eStatusOK;
    }
    const int nComps = (int)dst->getComponentsCount();
    const bool hasFill = filled && !filled->empty() && src && !PassExec::isEmptyRect(valid);
    const std::size_t width = (std::size_t)(area.x2 - area.x1);
    const std::size_t extentWidth = (std::size_t)extent.width();
    std::unique_ptr<Image::ReadAccess> srcAccess;
    RectI srcBounds;
    int srcNComps = 0;
    if (hasFill) {
        srcAccess.reset(new Image::ReadAccess(src.get()));
        srcBounds = src->getBounds();
        srcNComps = (int)src->getComponentsCount();
    }
    std::vector<float> srcRow(hasFill ? width * kNPlanes : 0);
    std::vector<float> alpha(hasFill ? width : 0);
    std::vector<float> mask(hasFill ? width : 0);
    Image::WriteAccess access(dst.get());

    for (int y = area.y1; y < area.y2; ++y) {
        float* row = (float*)access.pixelAt(area.x1, y);
        if (!row) {
            continue;
        }
        std::fill(row, row + width * (std::size_t)nComps, 0.f);
        const int x1 = std::max(area.x1, valid.x1);
        const int x2 = std::min(area.x2, valid.x2);
        if (!hasFill || (y < valid.y1) || (y >= valid.y2) || (x1 >= x2)) {
            continue;
        }
        const int n = x2 - x1;
        PassExec::readSourceRow(src.get(), srcAccess.get(), srcBounds, srcNComps, x1, y, n, kNPlanes, srcRow.data());
        for (int i = 0; i < n; ++i) {
            alpha[i] = srcRow[(std::size_t)i * kNPlanes + kAlphaPlane];
        }
        const float* weights = filled->data() + (std::size_t)(y - extent.y1) * extentWidth + (std::size_t)(x1 - extent.x1);
        EdgeFillKit::edgeMaskRow(alpha.data(), weights, n, mask.data());
        float* out = row + (std::size_t)(x1 - area.x1) * nComps;
        for (int i = 0; i < n; ++i) {
            for (int c = 0; c < nComps; ++c) {
                out[(std::size_t)i * nComps + c] = mask[i];
            }
        }
    }

    return eStatusOK;
}

// The source's colour plane, which the fill and the edge mask read whichever plane is rendered. A
// render of the edge mask layer alone resolves the source in that layer, which holds no colour; the
// colour plane the render's needed list carries is read then, so that the mask's weights are the
// colour's, from the same cached fill.
bool
sourceColourLayer(EffectInstance& effect,
                  int sourceInput,
                  double time,
                  ViewIdx view,
                  ImageLayerDesc* layer)
{
    if ((sourceInput < 0) || !effect.getInput(sourceInput)) {
        return false;
    }
    if (effect.resolveInputPlaneForRender(sourceInput, time, view, layer, NULL) && layer->isColorLayer()) {
        return true;
    }
    EffectInstance::ComponentsNeededMapPtr needed;
    if (!effect.getThreadLocalNeededComponents(&needed) || !needed) {
        return false;
    }
    const EffectInstance::ComponentsNeededMap::const_iterator found = needed->find(sourceInput);
    if (found == needed->end()) {
        return false;
    }
    for (const ImageLayerDesc& candidate : found->second) {
        if (candidate.isColorLayer() && (candidate.getNumComponents() > 0)) {
            *layer = candidate;

            return true;
        }
    }

    return false;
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

    Level base;
    base.resize(width, height);
    if (!EdgeFillKit::forEachRow(height, (std::size_t)width * kNPlanes, nThreads, cancel, [&](int y) {
            const std::size_t end = (std::size_t)(y + 1) * width;
            for (std::size_t i = (std::size_t)y * width; i < end; ++i) {
                const float w = weights[i];
                for (int p = 0; p < kAlphaPlane; ++p) {
                    base.planes[p][i] = (w > 0.f) ? (straightColour(source[(std::size_t)p * n + i], alpha[i], params.sourcePremultiplied) * w) : 0.f;
                }
                base.planes[kAlphaPlane][i] = std::max(w, 0.f);
            }
        })) {
        return false;
    }
    std::vector<float> fill[3];
    if (!pushPull(std::move(base), fill, nThreads, cancel)) {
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
    // The edge mask is computed from the source's colour planes, which a query for its own plane
    // does not read.
    list.gpuAccepts = [erodes](const GpuQuery& query) {
        return erodes && query.plane.isColorLayer();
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

    // An infinite extent cannot be read whole; the render then fails, and reads only its window.
    RectD whole = (outputRoD.isInfinite() ? renderWindow : outputRoD);
    whole.merge(renderWindow);
    const int sourceInput = getSourceInput();
    EffectInstancePtr source = (sourceInput >= 0) ? getInput(sourceInput) : EffectInstancePtr();
    if (source) {
        RoIMap::iterator found = ret->find(source);
        if (found != ret->end()) {
            found->second = whole;
        }
    }

    const EdgePushParams params = _baker.bake(KnobReader(time, view));
    EffectInstancePtr matte = getInput(kEdgePushInputMatte);
    if (!edgeFillMatteReadsInput(params.fill.matte) || !matte) {
        return;
    }
    RoIMap::iterator found = ret->find(matte);
    if (found != ret->end()) {
        found->second.merge(whole);
    } else {
        ret->insert(std::make_pair(matte, whole));
    }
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

    return RectI(outputRect.x1 - kWholeExtentHalo, outputRect.y1 - kWholeExtentHalo, outputRect.x2 + kWholeExtentHalo, outputRect.y2 + kWholeExtentHalo);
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

    if (params.fill.fillExtent != eEdgeFillExtentSourceRoDAndFormat) {
        return false;
    }
    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);
    const OfxPointD rs = scale.toOfxPointD();
    RectI formatPixels;
    formatPixels.x1 = (int)std::floor(format.x1 * rs.x);
    formatPixels.x2 = (int)std::ceil(format.x2 * rs.x);
    formatPixels.y1 = (int)std::floor(format.y1 * rs.y);
    formatPixels.y2 = (int)std::ceil(format.y2 * rs.y);
    if (formatPixels.isNull()) {
        return false;
    }
    rod->merge(formatPixels);

    return true;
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
        colourArgs.outputLayers.clear();
        for (const std::pair<ImageLayerDesc, ImagePtr>& output : args.outputLayers) {
            if (output.first.getLayerID() == maskLayer.getLayerID()) {
                if (output.second) {
                    maskPlanes.push_back(output.second);
                }
            } else {
                colourArgs.outputLayers.push_back(output);
            }
        }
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
                status = writeEdgeMaskPlane(dst, args.roi, noExtent, noExtent, WholeFrameCache::Result(), ImagePtr());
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
    const bool hasSource = sourceColourLayer(*this, sourceInput, args.time, args.view, &sourceLayer);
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
        for (const ImagePtr& dst : maskPlanes) {
            if (status == eStatusOK) {
                status = writeEdgeMaskPlane(dst, args.roi, valid, extent, needsMask ? filled : WholeFrameCache::Result(), maskSource);
            }
        }
    }

    return status;
} // EdgePush::renderOp

NATRON_NAMESPACE_EXIT
