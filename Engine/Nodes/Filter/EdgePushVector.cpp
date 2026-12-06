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

#include "EdgePushVector.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/GpuWeight.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Filter/LineSampler.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/WholeFrame.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectD.h"

#ifdef NATRON_HAVE_GPU
#include <initializer_list>
#include <span>

#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Nodes/Filter/EdgePushGpu.h"
#include "Engine/Nodes/Image/GpuRender.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
// Red, green, blue and alpha: the source planes the fill reads.
const int kNPlanes = 4;
const int kAlphaPlane = 3;
// The fill's red, green and blue, then the coverage, for each pixel of the push's state.
const int kStateChannels = 4;
const int kCoverage = 3;

// A gradient no longer than this gives no direction.
const float kGradientEpsilon = 1e-6f;

const int kMaxIterations = 100;
const double kMaxLength = 1000.;
const double kMaxBlur = 100.;

using EdgePushFill::straightColour;

// One row of one axis of a Gaussian blur of a width x height plane, its reads clamped to the plane.
void
blurRow(const float* in,
        float* out,
        int width,
        int height,
        const std::vector<float>& taps,
        bool vertical,
        int row)
{
    const int radius = (int)taps.size() - 1;

    for (int x = 0; x < width; ++x) {
        float acc = 0.f;
        for (int k = -radius; k <= radius; ++k) {
            const float v = vertical ? in[(std::size_t)std::clamp(row + k, 0, height - 1) * width + x] : in[(std::size_t)row * width + std::clamp(x + k, 0, width - 1)];
            acc += taps[std::abs(k)] * v;
        }
        out[(std::size_t)row * width + x] = acc;
    }
}

// Blurs plane, through scratch, by taps along its rows and then its columns.
bool
blurPlane(std::vector<float>* plane,
          std::vector<float>* scratch,
          int width,
          int height,
          const std::vector<float>& taps,
          int nThreads,
          RenderCancellation& cancel)
{
    if (taps.size() <= 1) {
        return true;
    }
    const std::size_t work = (std::size_t)width * taps.size() * 2;
    const float* in = plane->data();
    float* tmp = scratch->data();
    if (!EdgeFillKit::forEachRow(height, work, nThreads, cancel, [&](int row) { blurRow(in, tmp, width, height, taps, false, row); })) {
        return false;
    }
    float* out = plane->data();

    return EdgeFillKit::forEachRow(height, work, nThreads, cancel, [&](int row) { blurRow(tmp, out, width, height, taps, true, row); });
}

#ifdef NATRON_HAVE_GPU
// Mirrors EdgePushVectorParams in Kernels/edgepushvector.slang.
struct EdgePushVectorGpuParams {
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t extX1 = 0;
    int32_t extY1 = 0;
    int32_t srcX1 = 0;
    int32_t srcY1 = 0;
    int32_t srcX2 = 0;
    int32_t srcY2 = 0;
    uint32_t srcOffset = 0;
    uint32_t srcStride = 0;
    uint32_t srcChannels = 0;
    uint32_t flags = 0;
    uint32_t vertical = 0;
    int32_t radius = 0;
    uint32_t tapOffset = 0;
    uint32_t inStride = 0;
    uint32_t inChannel = 0;
    uint32_t nChannels = 0;
    float length = 0.f;
    int32_t steps = 0;
};
static_assert(sizeof(EdgePushVectorGpuParams) == 80);

// Mirrored in Kernels/edgepushvector.slang.
const uint32_t kGpuFlagSourcePremultiplied = 1;

// The floats a pixel the push's largest buffers hold, its state.
const int kGpuBufferFloats = kStateChannels;

// updateBuffer() writes at most 65536 bytes at a time.
const std::size_t kUploadFloats = 16384;

// Every kernel of Kernels/edgepushvector.slang binds these, in this order.
struct EdgePushVectorGpuBuffers {
    const gpu::GpuBuffer* source = nullptr;
    const gpu::GpuBuffer* weights = nullptr;
    const gpu::GpuBuffer* taps = nullptr;
    const gpu::GpuBuffer* in = nullptr;
    const gpu::GpuBuffer* aux = nullptr;
    const gpu::GpuBuffer* out = nullptr;
};

bool
dispatchPush(gpu::GpuRecordContext& ctx,
             gpu::GpuKernelId kernel,
             const EdgePushVectorGpuBuffers& b,
             const EdgePushVectorGpuParams& p,
             uint64_t workPerPixel)
{
    if (!p.width || !p.height) {
        return true;
    }
    if (!ctx.dispatch(kernel, { b.source, b.weights, b.taps, b.in, b.aux, b.out }, p, { p.width, p.height, 1 })) {
        return false;
    }
    ctx.computeBarrier();

    return (bool)ctx.chargeWork((uint64_t)p.width * p.height * workPerPixel);
}

// One axis of edgepushvector_blur from in, component inChannel of inStride floats a pixel, into out,
// two floats a pixel.
bool
dispatchBlurAxis(gpu::GpuRecordContext& ctx,
                 EdgePushVectorGpuBuffers b,
                 EdgePushVectorGpuParams p,
                 const gpu::GpuBuffer* in,
                 uint32_t inStride,
                 uint32_t inChannel,
                 uint32_t nChannels,
                 bool vertical,
                 const gpu::GpuBuffer* out)
{
    b.in = in;
    b.out = out;
    p.inStride = inStride;
    p.inChannel = inChannel;
    p.nChannels = nChannels;
    p.vertical = vertical ? 1u : 0u;

    return dispatchPush(ctx, gpu::GpuKernelId::edgepushvector_blur, b, p, (uint64_t)(2 * p.radius + 1) * nChannels);
}

// Records renderOp()'s colour output into io.filtered over io.output: EdgeFillKit's weights over
// io.domain, the scratch rect the halo gather sizes, the push's iterations over it, each its blurs,
// gradient and push as dispatches of their own, the fill, then EdgePush's composite. Without four
// processed channels, or with no overlap of the domain, the source passes through as on the CPU.
StatusEnum
recordEdgePushVectorGpu(const PassGpuIO& io,
                        const EdgeFillParams& fill,
                        const std::array<double, 3>& luma,
                        double erodeX,
                        double erodeY,
                        const EdgePushVectorFill::Settings& settings,
                        bool matteConnected)
{
    gpu::GpuRecordContext& ctx = io.context;
    const RectI& extent = io.domain;
    RectI overlap;
    const bool fills = (io.nComps == kNPlanes) && io.channels.all() && !PassExec::isEmptyRect(extent) && PassExec::intersectRects(io.output, extent, &overlap) && !PassExec::isEmptyRect(overlap);

    EdgePushGpu::Params p;
    p.flags = (fill.sourcePremultiplied ? EdgePushGpu::kFlagSourcePremultiplied : 0u) | (fill.premultiplyOutput ? EdgePushGpu::kFlagPremultiplyOutput : 0u);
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

    EdgePushGpu::Buffers b;
    b.source = hasSource ? io.source.buffer : flags;
    b.weights = flags;
    b.in = flags;
    b.flags = flags;
    b.out = io.filtered.buffer;
    if (!fills) {
        p.outWidth = (uint32_t)io.output.width();
        p.outHeight = (uint32_t)io.output.height();

        return EdgePushGpu::dispatch(ctx, gpu::GpuKernelId::edgepush_composite, b, p, p.outWidth, p.outHeight) ? eStatusOK : eStatusFailed;
    }

    const uint64_t pixels = (uint64_t)extent.width() * (uint64_t)extent.height();
    if ((pixels * kGpuBufferFloats > UINT32_MAX) || (extent.width() > EdgePushGpu::kMaxSide) || (extent.height() > EdgePushGpu::kMaxSide)) {
        return eStatusFailed;
    }
    gpu::GpuBuffer* weights = nullptr;
    if (!ctx.scratch((VkDeviceSize)pixels * sizeof(float), weights) || !weights) {
        return eStatusFailed;
    }
    const GpuImageView matte = (kEdgePushVectorInputMatte < (int)io.inputs.size()) ? io.inputs[kEdgePushVectorInputMatte] : GpuImageView();
    if (!EdgeFillKit::recordWeightsGpu(ctx, fill, luma.data(), extent, io.source, kAlphaPlane, matte, *weights, erodeX, erodeY, matteConnected)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();

    // The taps of both blurs, the matte's then the vector's, computed once on the CPU so that both
    // sides blur with the same weights.
    const std::vector<float> matteTaps = EdgePushVectorFill::gaussianTaps(settings.matteSigma);
    const std::vector<float> vectorTaps = EdgePushVectorFill::gaussianTaps(settings.vectorSigma);
    std::vector<float> taps = matteTaps;
    taps.insert(taps.end(), vectorTaps.begin(), vectorTaps.end());
    gpu::GpuBuffer* tapBuffer = nullptr;
    if (!ctx.scratch((VkDeviceSize)taps.size() * sizeof(float), tapBuffer) || !tapBuffer) {
        return eStatusFailed;
    }
    for (std::size_t first = 0; first < taps.size(); first += kUploadFloats) {
        const std::size_t count = std::min(kUploadFloats, taps.size() - first);
        if (!ctx.updateBuffer(*tapBuffer, (VkDeviceSize)first * sizeof(float), std::as_bytes(std::span<const float>(taps.data() + first, count)))) {
            return eStatusFailed;
        }
    }

    // Two states, four floats a pixel, take turns; the blurred coverage, the gradient and the blurs'
    // intermediate hold two floats a pixel.
    gpu::GpuBuffer* state[2] = { nullptr, nullptr };
    gpu::GpuBuffer* coverage = nullptr;
    gpu::GpuBuffer* gradient = nullptr;
    gpu::GpuBuffer* blurred = nullptr;
    for (gpu::GpuBuffer** buffer : { &state[0], &state[1] }) {
        if (!ctx.scratch((VkDeviceSize)pixels * kStateChannels * sizeof(float), *buffer) || !*buffer) {
            return eStatusFailed;
        }
    }
    for (gpu::GpuBuffer** buffer : { &coverage, &gradient, &blurred }) {
        if (!ctx.scratch((VkDeviceSize)pixels * 2 * sizeof(float), *buffer) || !*buffer) {
            return eStatusFailed;
        }
    }

    EdgePushVectorGpuParams s;
    s.width = (uint32_t)extent.width();
    s.height = (uint32_t)extent.height();
    s.extX1 = extent.x1;
    s.extY1 = extent.y1;
    s.srcX1 = p.srcX1;
    s.srcY1 = p.srcY1;
    s.srcX2 = p.srcX2;
    s.srcY2 = p.srcY2;
    s.srcOffset = p.srcOffset;
    s.srcStride = p.srcStride;
    s.srcChannels = p.srcChannels;
    s.flags = fill.sourcePremultiplied ? kGpuFlagSourcePremultiplied : 0u;
    s.length = settings.length;
    s.steps = LineSampler::steps(settings.length, 1, INT_MAX);
    EdgePushVectorGpuBuffers vb;
    vb.source = b.source;
    vb.weights = weights;
    vb.taps = tapBuffer;
    vb.in = flags;
    vb.aux = flags;
    vb.out = state[0];
    if (!dispatchPush(ctx, gpu::GpuKernelId::edgepushvector_init, vb, s, 1)) {
        return eStatusFailed;
    }

    EdgePushVectorGpuParams matteBlur = s;
    matteBlur.radius = (int32_t)matteTaps.size() - 1;
    matteBlur.tapOffset = 0;
    EdgePushVectorGpuParams vectorBlur = s;
    vectorBlur.radius = (int32_t)vectorTaps.size() - 1;
    vectorBlur.tapOffset = (uint32_t)matteTaps.size();
    const bool pushes = (settings.length > 0.f);
    int current = 0;
    for (int i = 0; pushes && (i < settings.iterations); ++i) {
        if (!dispatchBlurAxis(ctx, vb, matteBlur, state[current], kStateChannels, kCoverage, 1, false, blurred) || !dispatchBlurAxis(ctx, vb, matteBlur, blurred, 2, 0, 1, true, coverage)) {
            return eStatusFailed;
        }
        vb.in = coverage;
        vb.out = gradient;
        if (!dispatchPush(ctx, gpu::GpuKernelId::edgepushvector_gradient, vb, s, 4)) {
            return eStatusFailed;
        }
        if (!dispatchBlurAxis(ctx, vb, vectorBlur, gradient, 2, 0, 2, false, blurred) || !dispatchBlurAxis(ctx, vb, vectorBlur, blurred, 2, 0, 2, true, gradient)) {
            return eStatusFailed;
        }
        vb.in = state[current];
        vb.aux = gradient;
        vb.out = state[1 - current];
        if (!dispatchPush(ctx, gpu::GpuKernelId::edgepushvector_push, vb, s, (uint64_t)s.steps * 4 * kStateChannels)) {
            return eStatusFailed;
        }
        vb.aux = flags;
        current = 1 - current;
    }

    // edgepush_composite reads the fill in this layout.
    vb.in = state[current];
    vb.out = state[1 - current];
    if (!dispatchPush(ctx, gpu::GpuKernelId::edgepushvector_resolve, vb, s, 1)) {
        return eStatusFailed;
    }

    EdgePushGpu::Params composite = p;
    composite.flags |= EdgePushGpu::kFlagFill;
    composite.inWidth = p.extWidth;
    composite.inHeight = p.extHeight;
    composite.outWidth = (uint32_t)io.output.width();
    composite.outHeight = (uint32_t)io.output.height();
    b.weights = weights;
    b.in = state[1 - current];
    b.out = io.filtered.buffer;

    return EdgePushGpu::dispatch(ctx, gpu::GpuKernelId::edgepush_composite, b, composite, composite.outWidth, composite.outHeight) ? eStatusOK : eStatusFailed;
} // recordEdgePushVectorGpu
#endif // NATRON_HAVE_GPU
} // anonymous namespace

int
EdgePushVectorFill::gaussianRadius(float sigma)
{
    return (sigma > 0.f) ? (int)std::ceil(3. * (double)sigma) : 0;
}

std::vector<float>
EdgePushVectorFill::gaussianTaps(float sigma)
{
    const int radius = gaussianRadius(sigma);
    std::vector<double> weights((std::size_t)radius + 1, 1.);
    double sum = 1.;

    for (int k = 1; k <= radius; ++k) {
        weights[k] = std::exp(-((double)k * k) / (2. * (double)sigma * (double)sigma));
        sum += 2. * weights[k];
    }
    std::vector<float> taps(weights.size());
    for (std::size_t k = 0; k < weights.size(); ++k) {
        taps[k] = (float)(weights[k] / sum);
    }

    return taps;
}

int
EdgePushVectorFill::reach(const Settings& settings,
                          double erodeX,
                          double erodeY)
{
    const double erode = std::ceil(std::max(std::fabs(erodeX), std::fabs(erodeY)));
    if (!(settings.length > 0.f)) {
        return (int)std::min(erode, (double)(INT_MAX / 4));
    }
    const double push = std::ceil((double)settings.length) + 1.;
    const double perIteration = push + (double)gaussianRadius(settings.matteSigma) + 1. + (double)gaussianRadius(settings.vectorSigma);
    const double total = erode + (double)std::max(settings.iterations, 0) * perIteration;

    return (int)std::min(total, (double)(INT_MAX / 4));
}

bool
EdgePushVectorFill::compute(const EdgeFillParams& params,
                            const double luma[3],
                            const EdgeFillMatte* matte,
                            const RectI& window,
                            const float* source,
                            double erodeX,
                            double erodeY,
                            const Settings& settings,
                            int nThreads,
                            RenderCancellation& cancel,
                            std::vector<float>* result)
{
    result->clear();
    if (PassExec::isEmptyRect(window)) {
        return true;
    }
    const int width = window.width();
    const int height = window.height();
    const std::size_t n = (std::size_t)width * (std::size_t)height;

    std::vector<float> weights;
    if (!EdgeFillKit::computeWeights(params, luma, window, source + kAlphaPlane * n, matte, &weights, erodeX, erodeY, nThreads, cancel)) {
        return false;
    }

    // The colour times the coverage, and the coverage, interleaved as the GPU holds them.
    std::vector<float> state(n * kStateChannels);
    const bool premultiplied = params.sourcePremultiplied;
    if (!EdgeFillKit::forEachRow(height, (std::size_t)width, nThreads, cancel, [&](int row) {
            for (int x = 0; x < width; ++x) {
                const std::size_t i = (std::size_t)row * width + x;
                const float w = weights[i];
                const float a = source[kAlphaPlane * n + i];
                for (int c = 0; c < kCoverage; ++c) {
                    state[i * kStateChannels + c] = w * straightColour(source[c * n + i], a, premultiplied);
                }
                state[i * kStateChannels + kCoverage] = w;
            }
        })) {
        return false;
    }

    const std::vector<float> matteTaps = gaussianTaps(settings.matteSigma);
    const std::vector<float> vectorTaps = gaussianTaps(settings.vectorSigma);
    const bool pushes = (settings.length > 0.f);
    const float length = settings.length;
    const float lengthSq = length * length;
    const int steps = LineSampler::steps(length, 1, INT_MAX);
    std::vector<float> next(pushes ? n * kStateChannels : 0);
    std::vector<float> coverage(pushes ? n : 0);
    std::vector<float> gradX(pushes ? n : 0);
    std::vector<float> gradY(pushes ? n : 0);
    std::vector<float> scratch(pushes ? n : 0);
    for (int iteration = 0; pushes && (iteration < settings.iterations); ++iteration) {
        for (std::size_t i = 0; i < n; ++i) {
            coverage[i] = state[i * kStateChannels + kCoverage];
        }
        if (!blurPlane(&coverage, &scratch, width, height, matteTaps, nThreads, cancel)) {
            return false;
        }
        if (!EdgeFillKit::forEachRow(height, (std::size_t)width, nThreads, cancel, [&](int row) {
                const int below = std::max(row - 1, 0);
                const int above = std::min(row + 1, height - 1);
                for (int x = 0; x < width; ++x) {
                    const std::size_t i = (std::size_t)row * width + x;
                    const float right = coverage[(std::size_t)row * width + std::min(x + 1, width - 1)];
                    const float left = coverage[(std::size_t)row * width + std::max(x - 1, 0)];
                    gradX[i] = 0.5f * (right - left);
                    gradY[i] = 0.5f * (coverage[(std::size_t)above * width + x] - coverage[(std::size_t)below * width + x]);
                }
            })) {
            return false;
        }
        if (!blurPlane(&gradX, &scratch, width, height, vectorTaps, nThreads, cancel) || !blurPlane(&gradY, &scratch, width, height, vectorTaps, nThreads, cancel)) {
            return false;
        }

        const float* from = state.data();
        float* to = next.data();
        if (!EdgeFillKit::forEachRow(height, (std::size_t)width * (std::size_t)steps * 4, nThreads, cancel, [&](int row) {
                for (int x = 0; x < width; ++x) {
                    const std::size_t i = (std::size_t)row * width + x;
                    const float* own = from + i * kStateChannels;
                    float* out = to + i * kStateChannels;
                    for (int c = 0; c < kStateChannels; ++c) {
                        out[c] = own[c];
                    }
                    const float a = own[kCoverage];
                    if (!(a < 1.f)) {
                        continue;
                    }
                    const float gx = gradX[i];
                    const float gy = gradY[i];
                    const float len = std::sqrt(gx * gx + gy * gy);
                    if (!(len > kGradientEpsilon) || !std::isfinite(len)) {
                        continue;
                    }
                    const float dx = length * (gx / len);
                    const float dy = length * (gy / len);
                    // In absolute pixel coordinates, so that the taps' weights round the same in
                    // every window that holds the pixel.
                    const float cx = (float)(window.x1 + x) + 0.5f;
                    const float cy = (float)(window.y1 + row) + 0.5f;
                    float acc[kStateChannels] = { 0.f, 0.f, 0.f, 0.f };
                    for (int s = 0; s < steps; ++s) {
                        const float t = LineSampler::stepPosition(s, steps);
                        const LineSampler::Bilinear tap = LineSampler::bilinear(cx + t * dx, cy + t * dy);
                        const int x0 = tap.x0 - window.x1;
                        const int y0 = tap.y0 - window.y1;
                        const int xs[4] = { x0, x0 + 1, x0, x0 + 1 };
                        const int ys[4] = { y0, y0, y0 + 1, y0 + 1 };
                        const float ws[4] = { tap.w00, tap.w10, tap.w01, tap.w11 };
                        float v[kStateChannels] = { 0.f, 0.f, 0.f, 0.f };
                        for (int corner = 0; corner < 4; ++corner) {
                            if ((xs[corner] < 0) || (ys[corner] < 0) || (xs[corner] >= width) || (ys[corner] >= height)) {
                                continue;
                            }
                            // A pixel further than Length away is never read, so that each push
                            // moves the colour no further than Length.
                            const int ox = xs[corner] - x;
                            const int oy = ys[corner] - row;
                            if ((float)(ox * ox + oy * oy) > lengthSq) {
                                continue;
                            }
                            const float* p = from + ((std::size_t)ys[corner] * width + xs[corner]) * kStateChannels;
                            for (int c = 0; c < kStateChannels; ++c) {
                                v[c] += ws[corner] * p[c];
                            }
                        }
                        for (int c = 0; c < kStateChannels; ++c) {
                            acc[c] += v[c];
                        }
                    }
                    for (int c = 0; c < kStateChannels; ++c) {
                        const float pushed = acc[c] / (float)steps;
                        out[c] = own[c] + (1.f - a) * pushed;
                    }
                }
            })) {
            return false;
        }
        state.swap(next);
    }

    result->assign(n * (1 + kCoverage), 0.f);
    float* out = result->data();
    std::copy(weights.begin(), weights.end(), out);
    if (!EdgeFillKit::forEachRow(height, (std::size_t)width, nThreads, cancel, [&](int row) {
            for (int x = 0; x < width; ++x) {
                const std::size_t i = (std::size_t)row * width + x;
                const float a = state[i * kStateChannels + kCoverage];
                for (int c = 0; c < kCoverage; ++c) {
                    out[(1 + c) * n + i] = (a > EdgePush::kAlphaEpsilon) ? (state[i * kStateChannels + c] / a) : 0.f;
                }
            }
        })) {
        return false;
    }

    return true;
} // EdgePushVectorFill::compute

void
EdgePushVectorOp::createKnobs(KnobHolder* holder,
                              const KnobPagePtr& page)
{
    this->holder = holder;
    fillKnobs.createMatteKnobs(holder, page);

    KnobDoublePtr lengthKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Length"));
    lengthKnob->setName(kEdgePushVectorParamLength);
    lengthKnob->setValueRole(eValueRoleSize);
    lengthKnob->setHintToolTip(EffectInstance::tr("How far, at most, in pixels, each iteration pushes the colour along the matte's normal: every pixel that is not solid averages the colour over this many pixels towards the solid side, reading no pixel further than Length away. The colour reaches at most Length times Iterations pixels from the edge; with both blurs 0 it moves about one pixel an iteration, and below 1 it does not move. The size follows the render scale. 0 pushes nothing."));
    lengthKnob->setSpatial(true);
    lengthKnob->setMinimum(0.);
    lengthKnob->setMaximum(kMaxLength);
    lengthKnob->setDisplayMinimum(0.);
    lengthKnob->setDisplayMaximum(20.);
    lengthKnob->setIncrement(0.1);
    lengthKnob->setDecimals(1);
    lengthKnob->setDefaultValue(3.);
    page->addKnob(lengthKnob);
    length = lengthKnob;

    KnobIntPtr iterationsKnob = AppManager::createKnob<KnobInt>(holder, EffectInstance::tr("Iterations"));
    iterationsKnob->setName(kEdgePushVectorParamIterations);
    iterationsKnob->setHintToolTip(EffectInstance::tr("How many pushes are made, each from the edge the previous one grew, with the normal taken again from the grown matte, so that the colour follows the edge's curves. 0 leaves the fill black."));
    iterationsKnob->setMinimum(0);
    iterationsKnob->setMaximum(kMaxIterations);
    iterationsKnob->setDisplayMinimum(1);
    iterationsKnob->setDisplayMaximum(20);
    iterationsKnob->setDefaultValue(5);
    page->addKnob(iterationsKnob);
    iterations = iterationsKnob;

    KnobDoublePtr matteBlurKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Matte Blur"));
    matteBlurKnob->setName(kEdgePushVectorParamMatteBlur);
    matteBlurKnob->setValueRole(eValueRoleSize);
    matteBlurKnob->setHintToolTip(EffectInstance::tr("The size, in pixels, of the Gaussian blur of the solid weight before its slope gives the direction of the push. More smooths the direction around small details and lets the push reach pixels further from the edge; a pixel where the blurred weight is flat is not pushed. The size follows the render scale. 0 takes the slope of the weight itself."));
    matteBlurKnob->setSpatial(true);
    matteBlurKnob->setMinimum(0.);
    matteBlurKnob->setMaximum(kMaxBlur);
    matteBlurKnob->setDisplayMinimum(0.);
    matteBlurKnob->setDisplayMaximum(10.);
    matteBlurKnob->setIncrement(0.1);
    matteBlurKnob->setDecimals(1);
    matteBlurKnob->setDefaultValue(1.);
    page->addKnob(matteBlurKnob);
    matteBlur = matteBlurKnob;

    KnobDoublePtr vectorBlurKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Vector Blur"));
    vectorBlurKnob->setName(kEdgePushVectorParamVectorBlur);
    vectorBlurKnob->setValueRole(eValueRoleSize);
    vectorBlurKnob->setHintToolTip(EffectInstance::tr("The size, in pixels, of the Gaussian blur of the directions of the push, which smooths how they turn from pixel to pixel. The size follows the render scale. 0 leaves them as the slope gives them."));
    vectorBlurKnob->setSpatial(true);
    vectorBlurKnob->setMinimum(0.);
    vectorBlurKnob->setMaximum(kMaxBlur);
    vectorBlurKnob->setDisplayMinimum(0.);
    vectorBlurKnob->setDisplayMaximum(10.);
    vectorBlurKnob->setIncrement(0.1);
    vectorBlurKnob->setDecimals(1);
    vectorBlurKnob->setDefaultValue(1.);
    page->addKnob(vectorBlurKnob);
    vectorBlur = vectorBlurKnob;

    fillKnobs.createFillExtentKnob(holder, page);
    fillKnobs.createOutputKnobs(holder, page);
}

EdgePushVectorOp::Params
EdgePushVectorOp::bake(const KnobReader& reader) const
{
    Params params;

    params.fill = fillKnobs.read(reader);
    params.length = std::clamp((double)reader.value(length), 0., kMaxLength);
    params.iterations = std::clamp((int)reader.value(iterations), 0, kMaxIterations);
    params.matteBlur = std::clamp((double)reader.value(matteBlur), 0., kMaxBlur);
    params.vectorBlur = std::clamp((double)reader.value(vectorBlur), 0., kMaxBlur);

    return params;
}

bool
EdgePushVectorOp::isIdentity(const Params& /*params*/,
                             const PassContext& /*context*/) const
{
    return false;
}

EdgePushVectorFill::Settings
EdgePushVectorOp::settings(const Params& params,
                           const PassContext& context)
{
    const double scale = context.scale.toOfxPointD().x;
    EdgePushVectorFill::Settings settings;

    settings.length = (float)(params.length * scale);
    settings.iterations = params.iterations;
    settings.matteSigma = (float)(params.matteBlur * scale);
    settings.vectorSigma = (float)(params.vectorBlur * scale);

    return settings;
}

int
EdgePushVectorOp::halo(const Params& params,
                       const PassContext& context)
{
    double erodeX = 0.;
    double erodeY = 0.;

    EdgeFillKit::erodeRadii(params.fill, context.scale, context.pixelAspectRatio, &erodeX, &erodeY);

    return EdgePushVectorFill::reach(settings(params, context), erodeX, erodeY);
}

PassList
EdgePushVectorOp::haloPasses(int halo)
{
    PassList list = EdgePushFill::compositePasses(EdgeFillParams());
    Pass gather = Pass::gather(halo, halo, false /*perPlane*/, std::function<PassRowFn(const PassScratch&)>());

    gather.growX = 0;
    gather.growY = 0;
    list.passes.push_back(std::move(gather));

    return list;
}

PassList
EdgePushVectorOp::passes(const Params& params,
                         const PassContext& context) const
{
    PassList list = haloPasses(halo(params, context));

    list.passes.front() = EdgePushFill::compositePasses(params.fill).passes.front();
#ifdef NATRON_HAVE_GPU
    double erodeX = 0.;
    double erodeY = 0.;
    EdgeFillKit::erodeRadii(params.fill, context.scale, context.pixelAspectRatio, &erodeX, &erodeY);
    std::array<double, 3> luma;
    EdgeFillKit::workingLuma(holder ? holder->getApp() : AppInstancePtr(), luma.data());
    const bool erodes = EdgeFillKit::canErodeOnGpu(erodeX, erodeY);
    const KnobHolder* node = holder;
    // The edge mask is computed from the source's colour planes, which a query for its own plane
    // does not read. The domain lies within the output's region, whose state buffers, four floats
    // a pixel, are the largest the recorder allocates; a region the device cannot bind renders on
    // the CPU.
    list.gpuAccepts = [erodes, node](const GpuQuery& query) {
        if (!erodes || !query.plane.isColorLayer()) {
            return false;
        }
        // Reading the region of definition does not change the node.
        EffectInstance* effect = const_cast<EffectInstance*>(dynamic_cast<const EffectInstance*>(node));
        RectI extent;

        return effect && EdgeFillKit::fillExtentPixels(*effect, query.time, query.view, query.mappedScale, &extent) && (extent.width() <= EdgePushGpu::kMaxSide) && (extent.height() <= EdgePushGpu::kMaxSide) && wholeFrameFitsGpu(extent, kGpuBufferFloats, query.maxScratchBytes);
    };
    const EdgeFillParams fill = params.fill;
    const EdgePushVectorFill::Settings pushSettings = settings(params, context);
    // Whether the Matte input is connected, which a view with no pixels cannot tell from a missing one.
    const EffectInstance* matteEffect = dynamic_cast<const EffectInstance*>(node);
    const bool matteConnected = matteEffect && (matteEffect->getInput(kEdgePushVectorInputMatte) != nullptr);
    list.gpu = [fill, luma, erodeX, erodeY, pushSettings, matteConnected](const PassGpuIO& io) {
        return recordEdgePushVectorGpu(io, fill, luma, erodeX, erodeY, pushSettings, matteConnected);
    };
#endif

    return list;
}

std::optional<GpuWeight>
EdgePushVectorOp::gpuWeight(const Params& params,
                            const PassContext& context) const
{
    return gpuSizeScaledWeight((double)halo(params, context));
}

EdgePushVector::EdgePushVector(NodePtr node)
    : ImageNode<EdgePushVectorOp>(node)
{
}

EdgePushVector::~EdgePushVector()
{
}

void
EdgePushVector::initializeKnobs()
{
    ImageNode<EdgePushVectorOp>::initializeKnobs();
    NodePtr node = getNode();
    const KnobLayerSelectPtr maskLayer = op().fillKnobs.edgeMaskLayer.lock();
    if (node && maskLayer) {
        node->declareLayerKnob(maskLayer, -1, LayerKnobSpec::eRoleTarget);
    }
}

void
EdgePushVector::addProducedPlanes(double time,
                                  ViewIdx view,
                                  std::list<ImageLayerDesc>* planes)
{
    ImageLayerDesc layer;

    if (op().fillKnobs.resolveEdgeMaskLayer(*this, getSourceInput(), time, view, &layer)) {
        planes->push_back(layer);
    }
}

void
EdgePushVector::getRegionsOfInterest(double time,
                                     const RenderScale& scale,
                                     const RectD& outputRoD,
                                     const RectD& renderWindow,
                                     ViewIdx view,
                                     RoIMap* ret)
{
    ImageNode<EdgePushVectorOp>::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    const EdgePushVectorParams params = op().bake(KnobReader(time, view));
    const EffectInstancePtr matte = getInput(kEdgePushVectorInputMatte);
    if (!edgeFillMatteReadsInput(params.fill.matte) || !matte) {
        return;
    }
    const PassContext context = getPassContext(time, view, scale);
    const int halo = EdgePushVectorOp::halo(params, context);
    const RectI window = PassExec::toPixelEnclosing(renderWindow, scale, context.pixelAspectRatio);
    const RectD roi = PassExec::toCanonical(RectI(window.x1 - halo, window.y1 - halo, window.x2 + halo, window.y2 + halo), scale, context.pixelAspectRatio);
    RoIMap::iterator found = ret->find(matte);
    if (found != ret->end()) {
        found->second.merge(roi);
    } else {
        ret->insert(std::make_pair(matte, roi));
    }
}

bool
EdgePushVector::opPassesInputLayer(int inputNb,
                                   const ImageLayerDesc& plane,
                                   double time,
                                   ViewIdx view,
                                   ImageLayerDesc* layer) const
{
    if (inputNb != kEdgePushVectorInputMatte) {
        *layer = plane;

        return true;
    }

    // Resolving only reads knobs and the inputs' layers.
    return const_cast<EdgePushVector*>(this)->resolveInputPlaneForRender(kEdgePushVectorInputMatte, time, view, layer, NULL);
}

RectI
EdgePushVector::opPassesInputRoI(int inputNb,
                                 double time,
                                 ViewIdx view,
                                 const RectI& outputRect,
                                 const RenderScale& scale) const
{
    if (inputNb != kEdgePushVectorInputMatte) {
        return outputRect;
    }
    const int halo = EdgePushVectorOp::halo(op().bake(KnobReader(time, view)), getPassContext(time, view, scale));

    return RectI(outputRect.x1 - halo, outputRect.y1 - halo, outputRect.x2 + halo, outputRect.y2 + halo);
}

bool
EdgePushVector::clipRegionOfDefinition(double time,
                                       const RenderScale& scale,
                                       ViewIdx view,
                                       const EffectInstancePtr& /*source*/,
                                       const RectI& /*srcRoD*/,
                                       RectI* rod)
{
    const EdgePushVectorParams params = op().bake(KnobReader(time, view));

    return EdgeFillKit::joinFillExtent(*this, params.fill.fillExtent, scale, rod);
}

StatusEnum
EdgePushVector::renderOp(const RenderActionArgs& args,
                         const StagePlan& plan)
{
    const int sourceInput = plan.sourceInput;
    const EdgePushVectorParams params = op().bake(KnobReader(args.time, args.view));
    const PassContext context = getPassContext(args.time, args.view, args.mappedScale);
    RectI extent;
    if (!passScratchRect(*this, plan, EdgePushVectorOp::haloPasses(EdgePushVectorOp::halo(params, context)), args.roi, args.time, args.mappedScale, args.view, &extent)) {
        return eStatusFailed;
    }

    ImageLayerDesc maskLayer;
    const bool hasMaskLayer = op().fillKnobs.resolveEdgeMaskLayer(*this, sourceInput, args.time, args.view, &maskLayer);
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
    const RectI sourceFrame = passInputRoDPixels(*this, sourceInput, args.time, args.mappedScale, args.view);
    const bool hasFrame = !PassExec::isEmptyRect(sourceFrame);
    RectI overlap;
    const bool overlapsExtent = !PassExec::isEmptyRect(extent) && PassExec::intersectRects(args.roi, extent, &overlap) && !PassExec::isEmptyRect(overlap);
    const bool needsFill = fourChannels && (plan.mix != 0.) && overlapsExtent;
    const bool needsMask = !maskPlanes.empty() && overlapsExtent && hasFrame;
    const RectI noExtent(0, 0, 0, 0);
    if (!needsFill && !needsMask) {
        StatusEnum status = colourArgs.outputLayers.empty() ? eStatusOK : runPassesCpu(*this, plan, colourArgs, EdgePushFill::compositePasses(params.fill));
        for (const ImagePtr& dst : maskPlanes) {
            if (status == eStatusOK) {
                status = EdgeFillKit::writeEdgeMaskPlane(dst, args.roi, noExtent, noExtent, nullptr, ImagePtr());
            }
        }

        return status;
    }

    double erodeX = 0.;
    double erodeY = 0.;
    EdgeFillKit::erodeRadii(params.fill, context.scale, context.pixelAspectRatio, &erodeX, &erodeY);
    std::array<double, 3> luma;
    EdgeFillKit::workingLuma(getApp(), luma.data());

    ImageLayerDesc sourceLayer;
    const bool hasSource = EdgeFillKit::sourceColourLayer(*this, sourceInput, args.time, args.view, &sourceLayer);
    const bool readsMatte = edgeFillMatteReadsInput(params.fill.matte) && getInput(kEdgePushVectorInputMatte);

    RenderCancellation cancel(this);
    const int nThreads = appPTR->getNCPUsAvailableForEffect();
    ImagePtr src;
    if (hasSource) {
        RectI sourceRoI;
        // Mapped to the clip's components, as runPassesCpu() reads the source.
        src = getImage(sourceInput, args.time, args.mappedScale, args.view, NULL, &sourceLayer, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &sourceRoI);
    }
    std::shared_ptr<const EdgeFillMatte> matte;
    if (readsMatte) {
        ImageLayerDesc layer;
        if (resolveInputPlaneForRender(kEdgePushVectorInputMatte, args.time, args.view, &layer, NULL)) {
            RectI roiPixel;
            const ImagePtr image = getImage(kEdgePushVectorInputMatte, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roiPixel);
            matte = EdgeFillMatte::fromImage(image, extent);
        }
    }
    if (cancel.check() || (src && !PassExec::isFloatImage(src))) {
        return eStatusFailed;
    }

    std::vector<float> source;
    if (!EdgePushFill::readSourcePlanes(src, extent, nThreads, cancel, &source)) {
        return eStatusFailed;
    }
    std::shared_ptr<std::vector<float>> result = std::make_shared<std::vector<float>>();
    if (!EdgePushVectorFill::compute(params.fill, luma.data(), matte.get(), extent, source.data(), erodeX, erodeY, EdgePushVectorOp::settings(params, context), nThreads, cancel, result.get())) {
        return eStatusFailed;
    }
    const WholeFrameCache::Result filled = result;

    StatusEnum status = colourArgs.outputLayers.empty() ? eStatusOK : (needsFill ? runPassesCpu(*this, plan, colourArgs, EdgePushFill::compositePasses(params.fill, filled, extent)) : runPassesCpu(*this, plan, colourArgs, EdgePushFill::compositePasses(params.fill)));
    if (!maskPlanes.empty()) {
        RectI valid = noExtent;
        if (!PassExec::intersectRects(sourceFrame, extent, &valid)) {
            valid = noExtent;
        }
        // The result's first plane is the solid weights over the extent.
        const float* weights = (needsMask && !filled->empty()) ? filled->data() : nullptr;
        const ImagePtr maskSource = needsMask ? src : ImagePtr();
        for (const ImagePtr& dst : maskPlanes) {
            if (status == eStatusOK) {
                status = EdgeFillKit::writeEdgeMaskPlane(dst, args.roi, valid, extent, weights, maskSource);
            }
        }
    }

    return status;
} // EdgePushVector::renderOp

NATRON_NAMESPACE_EXIT
