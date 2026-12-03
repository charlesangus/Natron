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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/BlurKernels.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Image/ColorMath.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/RectD.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBlur.h"
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
// The running result, filled with the source; the copy of it each slice blurs; the source's alpha,
// in its plane 3 only.
const int kSlotResult = 0;
const int kSlotBlur = 1;
const int kSlotAlpha = 2;

// The planes of a pixel the node works on: red, green, blue and alpha, in that order.
const int kNPlanes = 4;
const int kAlphaPlane = 3;

/// The size of each axis in pixels at the render scale.
struct PixelSizes {
    double x;
    double y;
    // The fill's erosion radii, signed.
    double erodeX;
    double erodeY;
};

PixelSizes
pixelSizes(const EdgePushParams& params,
           const PassContext& context)
{
    const OfxPointD rs = context.scale.toOfxPointD();
    PixelSizes sizes;

    sizes.x = rs.x * (params.sizeX / context.pixelAspectRatio);
    sizes.y = rs.y * params.sizeY;
    sizes.erodeX = rs.x * (params.fill.erode / context.pixelAspectRatio);
    sizes.erodeY = rs.y * params.fill.erode;

    return sizes;
}

/// One slice's blur: the standard deviation and the FIR radius of each axis.
struct Slice {
    double sigmaX;
    double sigmaY;
    int radiusX;
    int radiusY;
};

/// The slices whose blur changes something, in order; the others merge the result over itself
/// unblurred, which the node leaves out.
std::vector<Slice>
activeSlices(const EdgePushParams& params,
             const PixelSizes& s)
{
    const std::vector<double> sx = EdgePush::sliceSigmas(s.x, params.slices);
    const std::vector<double> sy = EdgePush::sliceSigmas(s.y, params.slices);
    std::vector<Slice> out;

    for (std::size_t i = 0; i < sx.size(); ++i) {
        Slice slice;
        slice.sigmaX = sx[i];
        slice.sigmaY = sy[i];
        slice.radiusX = BlurKernels::LineFilter::firGaussianRadius(sx[i]);
        slice.radiusY = BlurKernels::LineFilter::firGaussianRadius(sy[i]);
        if (slice.radiusX || slice.radiusY) {
            out.push_back(slice);
        }
    }

    return out;
}

using LineFilterPtr = std::shared_ptr<const BlurKernels::LineFilter>;

/// Filters each line the executor hands over with filter, through a scratch owned by the chunk.
/// A FIR column block always goes through applyColumns(), even a last block of one column.
std::function<PassLineFn()>
lineWorker(const LineFilterPtr& filter,
           bool columns)
{
    if (filter->isIdentity()) {
        return std::function<PassLineFn()>();
    }

    return [filter, columns]() -> PassLineFn {
        std::shared_ptr<BlurKernels::LineScratch> scratch = std::make_shared<BlurKernels::LineScratch>();

        return [filter, columns, scratch](float* line, int length, std::ptrdiff_t stride, int count) {
            if (columns) {
                filter->applyColumns(line, length, stride, count, *scratch);
            } else {
                filter->apply(line, length, stride, *scratch);
            }
        };
    };
}

// What the fill needs besides the params: the Matte input's pixels and the working luma.
struct FillInputs {
    std::shared_ptr<const EdgeFillMatte> matte;
    double luma[3];

    FillInputs()
    {
        const double* fallback = ColorMath::acesCgLumaWeights();

        for (int i = 0; i < 3; ++i) {
            luma[i] = fallback[i];
        }
    }
};

// The solid weights of the whole scratch window, eroded, computed once by the first chunk of the
// pass that precedes the fill: the erosion reads neighbouring rows, which the fill rewrites.
struct ErodedWeights {
    std::once_flag once;
    std::vector<float> weights;
};

std::function<PassRowFn(const PassScratch&)>
erodedWeightsWorker(const std::shared_ptr<ErodedWeights>& state,
                    const EdgeFillParams& fill,
                    const FillInputs& inputs,
                    double erodeX,
                    double erodeY)
{
    return [state, fill, inputs, erodeX, erodeY](const PassScratch& scratch) -> PassRowFn {
        std::call_once(state->once, [&]() {
            if (scratch.nPlanes != kNPlanes) {
                return;
            }
            EdgeFillKit::computeWeights(fill, inputs.luma, scratch.rect, scratch.plane(kSlotResult, kAlphaPlane), inputs.matte.get(), &state->weights, erodeX, erodeY);
        });

        return [](int) {
        };
    };
}

// The source's alpha saved and, with extend, the running result started: the straight colour times
// the solid weight, with the weight as alpha. The straight colour of a premultiplied source is its
// colour divided by its alpha where that exceeds the epsilon. Like the passes after it, a no-op
// unless the four channels are processed.
std::function<PassRowFn(const PassScratch&)>
prepareWorker(bool extend,
              const EdgeFillParams& fill,
              const FillInputs& inputs,
              const std::shared_ptr<ErodedWeights>& eroded)
{
    return [extend, fill, inputs, eroded](const PassScratch& scratch) -> PassRowFn {
        return [&scratch, extend, fill, inputs, eroded](int row) {
            if (scratch.nPlanes != kNPlanes) {
                return;
            }
            const std::size_t offset = (std::size_t)row * scratch.width;
            float* alpha = scratch.plane(kSlotResult, kAlphaPlane) + offset;

            std::copy(alpha, alpha + scratch.width, scratch.plane(kSlotAlpha, kAlphaPlane) + offset);
            if (!extend) {
                return;
            }
            std::vector<float> rowWeights;
            const float* weights;
            if (eroded) {
                weights = eroded->weights.data() + offset;
            } else {
                rowWeights.resize((std::size_t)scratch.width);
                EdgeFillKit::weightsRow(fill, inputs.luma, alpha, inputs.matte.get(), scratch.rect.x1, scratch.rect.y1 + row, scratch.width, rowWeights.data());
                weights = rowWeights.data();
            }
            for (int i = 0; i < scratch.width; ++i) {
                const float a = alpha[i];
                const float w = weights[i];
                for (int p = 0; p < kAlphaPlane; ++p) {
                    float* colour = scratch.plane(kSlotResult, p) + offset;
                    if (!(w > 0.f)) {
                        colour[i] = 0.f;
                    } else if (fill.sourcePremultiplied && (a > EdgePush::kAlphaEpsilon)) {
                        colour[i] = colour[i] / a * w;
                    } else {
                        colour[i] = colour[i] * w;
                    }
                }
                alpha[i] = w;
            }
        };
    };
}

// The running result copied into the buffer a slice blurs.
std::function<PassRowFn(const PassScratch&)>
copyWorker()
{
    return [](const PassScratch& scratch) -> PassRowFn {
        return [&scratch](int line) {
            const int p = line / scratch.height;
            const int row = line % scratch.height;
            const std::size_t offset = (std::size_t)row * scratch.width;
            const float* result = scratch.plane(kSlotResult, p) + offset;

            std::copy(result, result + scratch.width, scratch.plane(kSlotBlur, p) + offset);
        };
    };
}

// The running result over its blur, a + b * (1 - alpha a): what edgepush.slang's over computes.
std::function<PassRowFn(const PassScratch&)>
overWorker()
{
    return [](const PassScratch& scratch) -> PassRowFn {
        return [&scratch](int row) {
            if (scratch.nPlanes != kNPlanes) {
                return;
            }
            const std::size_t offset = (std::size_t)row * scratch.width;
            float* alpha = scratch.plane(kSlotResult, kAlphaPlane) + offset;

            for (int i = 0; i < scratch.width; ++i) {
                const float t = 1.f - alpha[i];
                for (int p = 0; p < kNPlanes; ++p) {
                    float* a = scratch.plane(kSlotResult, p) + offset;
                    a[i] = a[i] + scratch.plane(kSlotBlur, p)[offset + i] * t;
                }
            }
        };
    };
}

// The extended colour, the result's colour divided by the grown alpha where that exceeds the
// epsilon, multiplied by the source's alpha with premultiplyOutput; the source's alpha restored.
std::function<PassRowFn(const PassScratch&)>
finishWorker(bool premultiplyOutput)
{
    return [premultiplyOutput](const PassScratch& scratch) -> PassRowFn {
        return [&scratch, premultiplyOutput](int row) {
            if (scratch.nPlanes != kNPlanes) {
                return;
            }
            const std::size_t offset = (std::size_t)row * scratch.width;
            float* alpha = scratch.plane(kSlotResult, kAlphaPlane) + offset;
            const float* source = scratch.plane(kSlotAlpha, kAlphaPlane) + offset;

            for (int p = 0; p < kAlphaPlane; ++p) {
                float* colour = scratch.plane(kSlotResult, p) + offset;
                for (int i = 0; i < scratch.width; ++i) {
                    float v = colour[i];
                    if (alpha[i] > EdgePush::kAlphaEpsilon) {
                        v = v / alpha[i];
                    }
                    colour[i] = premultiplyOutput ? v * source[i] : v;
                }
            }
            std::copy(source, source + scratch.width, alpha);
        };
    };
}

Pass
atSlot(Pass pass,
       int slot)
{
    pass.slot = slot;

    return pass;
}

#ifdef NATRON_HAVE_GPU
// Mirrors EdgePushParams in Kernels/edgepush.slang, which has no padding between members.
struct EdgePushGpuParams {
    int32_t bufX1;
    int32_t bufY1;
    uint32_t bufWidth;
    uint32_t bufHeight;
    int32_t extX1;
    int32_t extY1;
    uint32_t extWidth;
    uint32_t extHeight;
    int32_t outX1;
    int32_t outY1;
    uint32_t outWidth;
    uint32_t outHeight;
    uint32_t dstOffset;
    uint32_t dstStride;
    uint32_t channels;
    uint32_t active;
    int32_t srcX1;
    int32_t srcY1;
    int32_t srcX2;
    int32_t srcY2;
    uint32_t srcOffset;
    uint32_t srcStride;
    uint32_t extend;
    uint32_t sourcePremultiplied;
    uint32_t premultiplyOutput;
    float epsilon;
    float threshold;
    uint32_t edgeMode;
};
static_assert(sizeof(EdgePushGpuParams) == 112);
static_assert(offsetof(EdgePushGpuParams, dstOffset) == 48);
static_assert(offsetof(EdgePushGpuParams, srcX1) == 64);
static_assert(offsetof(EdgePushGpuParams, epsilon) == 100);

// The slices of edgePushPasses() as the GPU recorder runs them.
struct EdgePushGpuPlan {
    // There is a slice: the fill starts the running result and the finish ends it, as
    // prepareWorker() and finishWorker() do; without one both copy.
    bool extend = false;
    bool sourcePremultiplied = false;
    bool premultiplyOutput = false;
    float threshold = 1.f;
    struct GpuSlice {
        int radiusX = 0;
        int radiusY = 0;
        std::vector<float> weightsX;
        std::vector<float> weightsY;
    };
    std::vector<GpuSlice> slices;
};

// A tightly packed scratch buffer of nComps floats per pixel of rect.
gpu::GpuBlurImage
scratchImage(gpu::GpuBuffer* buffer,
             const RectI& rect,
             int nComps)
{
    gpu::GpuBlurImage image;

    image.buffer = buffer;
    image.bounds = PassExec::toGpuBlurRect(rect);
    image.strideFloats = (uint32_t)(rect.width() * nComps);

    return image;
}

// The float index of pixel (x, y) of image, or false when the image exceeds the kernels' 32-bit
// indices.
bool
gpuFloatIndex(const gpu::GpuBlurImage& image,
              int x,
              int y,
              int nComps,
              uint32_t* out)
{
    const uint64_t index = image.offsetFloats + (uint64_t)(y - image.bounds.y1) * image.strideFloats + (uint64_t)(x - image.bounds.x1) * nComps;
    const uint64_t end = image.offsetFloats + (uint64_t)(image.bounds.y2 - image.bounds.y1) * image.strideFloats;
    if ((index > UINT32_MAX) || (end > UINT32_MAX)) {
        return false;
    }
    *out = (uint32_t)index;

    return true;
}

// A scratch buffer for nComps floats per pixel of rect, at least one float.
bool
scratchFor(gpu::GpuRecordContext& ctx,
           const RectI& rect,
           int nComps,
           gpu::GpuBuffer** buffer)
{
    const uint64_t floats = PassExec::isEmptyRect(rect) ? 0 : (uint64_t)rect.width() * rect.height() * nComps;
    if (floats > UINT32_MAX) {
        return false;
    }
    gpu::GpuBuffer* out = nullptr;
    if (!ctx.scratch((VkDeviceSize)std::max<uint64_t>(floats, 1) * sizeof(float), out) || !out) {
        return false;
    }
    *buffer = out;

    return true;
}

bool
dispatchEdgePush(gpu::GpuRecordContext& ctx,
                 gpu::GpuKernelId kernel,
                 const gpu::GpuBuffer* in,
                 const gpu::GpuBuffer* blurred,
                 const gpu::GpuBuffer* out,
                 const EdgePushGpuParams& p,
                 uint32_t width,
                 uint32_t height)
{
    if (!width || !height) {
        return true;
    }

    return (bool)ctx.dispatch(kernel, { in, blurred, out }, p, { width, height, 1 });
}

/// The pass list on the GPU, over the CPU's buffer, io.domain. The running result is filled there
/// by io.edgeMode, as the CPU fills its own. Each slice reads the result past the buffer by the
/// same mode over the slice's radius, which gives the CPU's line ends to a blur that reads past
/// its domain, blurs that back over the buffer and merges the result over it. The finish then writes
/// io.filtered over io.output, zero outside the CPU's buffer as the CPU writes it. With fewer than
/// the four channels processed every pass leaves the source as it is, as on the CPU.
PassGpuRecorder
edgePushGpuRecorder(const std::shared_ptr<const EdgePushGpuPlan>& plan)
{
    return [plan](const PassGpuIO& io) -> StatusEnum {
        gpu::GpuRecordContext& ctx = io.context;
        const int nComps = io.nComps;
        const bool active = (nComps == kNPlanes) && io.channels.all();
        const gpu::GpuBlurImage filtered = PassExec::toGpuBlurImage(io.filtered);
        const RectI& domain = io.domain;

        EdgePushGpuParams base {};
        base.channels = (uint32_t)nComps;
        base.active = active ? 1u : 0u;
        base.extend = plan->extend ? 1u : 0u;
        base.sourcePremultiplied = plan->sourcePremultiplied ? 1u : 0u;
        base.premultiplyOutput = plan->premultiplyOutput ? 1u : 0u;
        base.epsilon = EdgePush::kAlphaEpsilon;
        base.threshold = plan->threshold;
        base.edgeMode = gpu::gpuEdgeMode(io.edgeMode);
        if (!PassExec::isEmptyRect(domain)) {
            base.bufX1 = domain.x1;
            base.bufY1 = domain.y1;
            base.bufWidth = (uint32_t)domain.width();
            base.bufHeight = (uint32_t)domain.height();
        }
        base.outX1 = io.output.x1;
        base.outY1 = io.output.y1;
        base.outWidth = (uint32_t)std::max(0, io.output.width());
        base.outHeight = (uint32_t)std::max(0, io.output.height());
        base.dstStride = filtered.strideFloats;
        if (!PassExec::isEmptyRect(io.output) && !gpuFloatIndex(filtered, io.output.x1, io.output.y1, nComps, &base.dstOffset)) {
            return eStatusFailed;
        }
        const gpu::GpuBuffer* sourceBuffer = io.source.buffer;
        const bool hasSource = sourceBuffer && !PassExec::isEmptyRect(io.sourceValid);
        if (hasSource) {
            const gpu::GpuBlurImage source = PassExec::toGpuBlurImage(io.source);
            base.srcX1 = io.sourceValid.x1;
            base.srcY1 = io.sourceValid.y1;
            base.srcX2 = io.sourceValid.x2;
            base.srcY2 = io.sourceValid.y2;
            base.srcStride = source.strideFloats;
            if (!gpuFloatIndex(source, io.sourceValid.x1, io.sourceValid.y1, nComps, &base.srcOffset)) {
                return eStatusFailed;
            }
        }

        gpu::GpuBuffer* result = nullptr;
        if (!scratchFor(ctx, domain, nComps, &result)) {
            return eStatusFailed;
        }
        if (!hasSource) {
            // The kernels still bind a source, which the empty source rect keeps unread.
            sourceBuffer = result;
        }
        if (PassExec::isEmptyRect(domain)) {
            // Every pixel of the window lies outside the empty buffer, so the finish writes zero.
            return dispatchEdgePush(ctx, gpu::GpuKernelId::edgepush_finish, result, sourceBuffer, filtered.buffer, base, base.outWidth, base.outHeight) ? eStatusOK : eStatusFailed;
        }

        EdgePushGpuParams fill = base;
        fill.extX1 = domain.x1;
        fill.extY1 = domain.y1;
        fill.extWidth = base.bufWidth;
        fill.extHeight = base.bufHeight;
        if (!dispatchEdgePush(ctx, gpu::GpuKernelId::edgepush_fill, sourceBuffer, sourceBuffer, result, fill, fill.extWidth, fill.extHeight)) {
            return eStatusFailed;
        }
        ctx.computeBarrier();

        if (active && !plan->slices.empty()) {
            int maxX = 0;
            int maxY = 0;
            for (const EdgePushGpuPlan::GpuSlice& slice : plan->slices) {
                maxX = std::max(maxX, slice.radiusX);
                maxY = std::max(maxY, slice.radiusY);
            }
            gpu::GpuBuffer* extended = nullptr;
            gpu::GpuBuffer* blurred = nullptr;
            if (!scratchFor(ctx, RectI(domain.x1 - maxX, domain.y1 - maxY, domain.x2 + maxX, domain.y2 + maxY), nComps, &extended) || !scratchFor(ctx, domain, nComps, &blurred)) {
                return eStatusFailed;
            }
            const gpu::GpuBlurImage blurImage = scratchImage(blurred, domain, nComps);
            for (const EdgePushGpuPlan::GpuSlice& slice : plan->slices) {
                const RectI extRect(domain.x1 - slice.radiusX, domain.y1 - slice.radiusY, domain.x2 + slice.radiusX, domain.y2 + slice.radiusY);
                EdgePushGpuParams extend = base;
                extend.extX1 = extRect.x1;
                extend.extY1 = extRect.y1;
                extend.extWidth = (uint32_t)extRect.width();
                extend.extHeight = (uint32_t)extRect.height();
                if (!dispatchEdgePush(ctx, gpu::GpuKernelId::edgepush_extend, result, result, extended, extend, extend.extWidth, extend.extHeight)) {
                    return eStatusFailed;
                }
                ctx.computeBarrier();

                const gpu::GpuBlurImage extImage = scratchImage(extended, extRect, nComps);
                gpu::GpuSeparableBlur blur;
                blur.src = extImage;
                blur.srcValid = extImage.bounds;
                blur.dst = blurImage;
                blur.output = blurImage.bounds;
                blur.domain = extImage.bounds;
                blur.channels = (uint32_t)nComps;
                blur.weightsX = slice.weightsX;
                blur.weightsY = slice.weightsY;
                if (!gpu::recordSeparableBlur(ctx, blur)) {
                    return eStatusFailed;
                }
                ctx.computeBarrier();

                if (!dispatchEdgePush(ctx, gpu::GpuKernelId::edgepush_over, blurred, blurred, result, base, base.bufWidth, base.bufHeight)) {
                    return eStatusFailed;
                }
                ctx.computeBarrier();
            }
        }

        return dispatchEdgePush(ctx, gpu::GpuKernelId::edgepush_finish, result, sourceBuffer, filtered.buffer, base, base.outWidth, base.outHeight) ? eStatusOK : eStatusFailed;
    };
} // edgePushGpuRecorder
#endif // NATRON_HAVE_GPU

/// The passes of one extension at pixel sizes s. Each slice's blur reads its radius beyond what
/// it writes, so the halo is the sum of the slices' radii. The source's fill and the blurs' line
/// ends follow edgeMode; the region of definition is the source's under either mode. Without an active slice the node is an
/// identity, so neither path starts or ends the running result: that would replace the colour
/// below the threshold, which the pass-through keeps.
PassList
edgePushPasses(const EdgePushParams& params,
               const PixelSizes& s,
               EdgeMode edgeMode,
               const FillInputs& inputs = FillInputs())
{
    const std::vector<Slice> slices = activeSlices(params, s);
    const bool extend = !slices.empty();

    PassList list;
    list.edgeMode = edgeMode;
    list.scratchSlots = 3;
    list.resultSlot = kSlotResult;

    // Each slice blurs the running result, which past the source varies as far as the earlier
    // slices reached: the scratch holds that much, and the last slice's line ends repeat its edge.
    list.stretchReachX = 0;
    list.stretchReachY = 0;
    for (std::size_t i = 0; i + 1 < slices.size(); ++i) {
        list.stretchReachX += slices[i].radiusX;
        list.stretchReachY += slices[i].radiusY;
    }

    std::shared_ptr<ErodedWeights> eroded;
    if (extend && ((s.erodeX != 0.) || (s.erodeY != 0.))) {
        eroded = std::make_shared<ErodedWeights>();
        Pass erosion = Pass::gather((int)std::ceil(std::fabs(s.erodeX)), (int)std::ceil(std::fabs(s.erodeY)), false, erodedWeightsWorker(eroded, params.fill, inputs, s.erodeX, s.erodeY));
        erosion.growX = 0;
        erosion.growY = 0;
        list.passes.push_back(erosion);
    }
    list.passes.push_back(Pass::point(false, prepareWorker(extend, params.fill, inputs, eroded)));
    for (const Slice& slice : slices) {
        const LineFilterPtr filterX = std::make_shared<const BlurKernels::LineFilter>(BlurKernels::LineFilter::firGaussian(slice.sigmaX, 0, edgeMode));
        const LineFilterPtr filterY = std::make_shared<const BlurKernels::LineFilter>(BlurKernels::LineFilter::firGaussian(slice.sigmaY, 0, edgeMode));
        // A FIR Gaussian sample costs its 2r + 1 taps, so the passes are split by taps rather than
        // by pixels, and it takes the columns a block of adjacent ones at a time.
        Pass passX = Pass::lineX(slice.radiusX, 0, lineWorker(filterX, false));
        passX.tapsPerSample = (std::size_t)(2 * slice.radiusX + 1);
        Pass passY = Pass::lineY(slice.radiusY, 0, lineWorker(filterY, true));
        passY.tapsPerSample = (std::size_t)(2 * slice.radiusY + 1);
        passY.columnBlock = BlurKernels::LineFilter::kColumnBlock;
        list.passes.push_back(Pass::point(true, copyWorker()));
        list.passes.push_back(atSlot(passX, kSlotBlur));
        list.passes.push_back(atSlot(passY, kSlotBlur));
        list.passes.push_back(Pass::point(false, overWorker()));
    }
    if (extend) {
        list.passes.push_back(Pass::point(false, finishWorker(params.fill.premultiplyOutput)));
    }

#ifdef NATRON_HAVE_GPU
    std::shared_ptr<EdgePushGpuPlan> plan = std::make_shared<EdgePushGpuPlan>();
    plan->extend = extend;
    plan->sourcePremultiplied = params.fill.sourcePremultiplied;
    plan->premultiplyOutput = params.fill.premultiplyOutput;
    plan->threshold = (float)params.fill.threshold;
    bool fits = true;
    for (const Slice& slice : slices) {
        EdgePushGpuPlan::GpuSlice g;
        g.radiusX = slice.radiusX;
        g.radiusY = slice.radiusY;
        g.weightsX = BlurKernels::LineFilter::firGaussianWeights(slice.sigmaX);
        g.weightsY = BlurKernels::LineFilter::firGaussianWeights(slice.sigmaY);
        plan->slices.push_back(g);
        fits = fits && (slice.radiusX <= (int)gpu::kGpuBlurMaxRadius) && (slice.radiusY <= (int)gpu::kGpuBlurMaxRadius);
    }
    // The recorder thresholds the source's alpha with a step: no other matte, ramp or erosion runs there.
    fits = fits && (params.fill.matte == eEdgeFillMatteSourceAlpha) && (params.fill.softness <= 0.) && (s.erodeX == 0.) && (s.erodeY == 0.);
    if (fits) {
        list.gpu = edgePushGpuRecorder(plan);
    }
#endif

    return list;
} // edgePushPasses
} // anonymous namespace

void
EdgePushOp::createKnobs(KnobHolder* holder,
                        const KnobPagePtr& page)
{
    fillKnobs.createMatteKnobs(holder, page);

    KnobDoublePtr sizeKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Size"));
    sizeKnob->setName(kEdgePushParamSize);
    sizeKnob->setValueRole(eValueRoleSize);
    sizeKnob->setHintToolTip(EffectInstance::tr("How far the colour is extended, in pixel units (>=0): the size (diameter) of the blur the slices add up to. The standard deviation of the corresponding Gaussian is size/2.4."));
    sizeKnob->setSpatial(true);
    sizeKnob->setMinimum(0.);
    sizeKnob->setMaximum(1000.);
    sizeKnob->setDisplayMinimum(0.);
    sizeKnob->setDisplayMaximum(100.);
    sizeKnob->setIncrement(0.1);
    sizeKnob->setDecimals(1);
    sizeKnob->setDefaultValue(10.);
    page->addKnob(sizeKnob);
    size = sizeKnob;

    KnobIntPtr slicesKnob = AppManager::createKnob<KnobInt>(holder, EffectInstance::tr("Slices"));
    slicesKnob->setName(kEdgePushParamSlices);
    slicesKnob->setHintToolTip(EffectInstance::tr("How many blurs, of growing size, extend the colour one after the other. More slices keep the colour sharper near the solid edge. 1 merges the solid pixels over a single blur of the size."));
    slicesKnob->setMinimum(1);
    slicesKnob->setMaximum(EdgePush::kMaxSlices);
    slicesKnob->setDisplayMinimum(1);
    slicesKnob->setDisplayMaximum(10);
    slicesKnob->setDefaultValue(5);
    page->addKnob(slicesKnob);
    slices = slicesKnob;

    fillKnobs.createOutputKnobs(holder, page);
} // EdgePushOp::createKnobs

void
EdgePushOp::bindKnobs(const KnobHolder* holder)
{
    fillKnobs.bind(holder);
    size = holder->getKnobByNameAndType<KnobDouble>(kEdgePushParamSize);
    slices = holder->getKnobByNameAndType<KnobInt>(kEdgePushParamSlices);
}

EdgePushOp::Params
EdgePushOp::bake(const KnobReader& reader) const
{
    Params params;

    params.fill = fillKnobs.read(reader);
    params.sizeX = params.sizeY = std::max(0., (double)reader.value(size));
    params.slices = std::min(EdgePush::kMaxSlices, std::max(1, (int)reader.value(slices)));

    return params;
}

bool
EdgePushOp::isIdentity(const Params& params,
                       const PassContext& context) const
{
    return activeSlices(params, pixelSizes(params, context)).empty();
}

PassList
EdgePushOp::passes(const Params& params,
                   const PassContext& context) const
{
    return edgePushPasses(params, pixelSizes(params, context), context.edgeMode);
}

std::optional<GpuWeight>
EdgePushOp::gpuWeight(const Params& params,
                      const PassContext& context) const
{
    const PixelSizes sizes = pixelSizes(params, context);

    return gpuSizeScaledWeight(std::max(sizes.x, sizes.y));
}

EdgePush::EdgePush(NodePtr node)
    : ImageNode<EdgePushOp>(node)
{
}

EdgePush::~EdgePush()
{
}

void
EdgePush::initializeKnobs()
{
    ImageNode<EdgePushOp>::initializeKnobs();
    _baker.bindKnobs(this);
}

// The Matte is read over the pixels the passes run over, which the source's region of interest
// covers.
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
    EffectInstancePtr matte = getInput(kEdgePushInputMatte);
    if (!edgeFillMatteReadsInput(params.fill.matte) || !matte) {
        return;
    }
    const PassContext context = getPassContext(time, view, scale);
    const RectI rectPixel = PassExec::toPixelEnclosing(renderWindow, scale, context.pixelAspectRatio);
    const RectI needed = passListSourceRoI(rectPixel, edgePushPasses(params, pixelSizes(params, context), context.edgeMode));
    const RectD matteRoI = PassExec::toCanonical(needed, scale, context.pixelAspectRatio);
    RoIMap::iterator found = ret->find(matte);
    if (found != ret->end()) {
        found->second.merge(matteRoI);
    } else {
        ret->insert(std::make_pair(matte, matteRoI));
    }
}

StatusEnum
EdgePush::renderOp(const RenderActionArgs& args,
                   const StagePlan& plan)
{
    const EdgePushParams params = _baker.bake(KnobReader(args.time, args.view));
    const PassContext context = getPassContext(args.time, args.view, args.mappedScale);
    FillInputs inputs;

    EdgeFillKit::workingLuma(getApp(), inputs.luma);
    PassList list = edgePushPasses(params, pixelSizes(params, context), context.edgeMode, inputs);
    if (edgeFillMatteReadsInput(params.fill.matte) && getInput(kEdgePushInputMatte) && !list.empty()) {
        RectI scratch;
        if (!passScratchRect(*this, plan, list, args.roi, args.time, args.mappedScale, args.view, &scratch)) {
            return eStatusFailed;
        }
        ImageLayerDesc layer;
        if (resolveInputPlaneForRender(kEdgePushInputMatte, args.time, args.view, &layer, NULL)) {
            RectI roiPixel;
            const ImagePtr image = getImage(kEdgePushInputMatte, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roiPixel);
            inputs.matte = EdgeFillMatte::fromImage(image, scratch);
        }
        list = edgePushPasses(params, pixelSizes(params, context), context.edgeMode, inputs);
    }

    return runPassesCpu(*this, plan, args, list);
}

RectI
EdgePush::getSourceRoI(const RectI& rect,
                       const RenderScale& scale,
                       const EdgePushParams& params)
{
    PassContext context;

    context.scale = scale;

    return passListSourceRoI(rect, edgePushPasses(params, pixelSizes(params, context), EdgeMode::Black));
}

std::vector<double>
EdgePush::sliceSigmas(double size,
                      int slices)
{
    const int n = std::max(1, slices);
    const double base = size / (2.4 * std::sqrt(n * (n + 1) * (n + 0.5) / 3.));
    std::vector<double> sigmas(n);

    for (int i = 0; i < n; ++i) {
        sigmas[i] = base * (i + 1);
    }

    return sigmas;
}

NATRON_NAMESPACE_EXIT
