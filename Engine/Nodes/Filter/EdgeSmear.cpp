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

#include "EdgeSmear.h"

#include <algorithm>
#include <array>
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
#include "Engine/ChoiceOption.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Filter/EdgePushMath.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/WholeFrame.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectD.h"
#include "Engine/TimeLine.h"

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
// The colour fill's three channels, then the coordinates' two.
const int kSmearChannels = 5;
const int kCoordXPlane = 3;
const int kCoordYPlane = 4;

const std::size_t kFillCacheCapacity = 2;

using EdgePushFill::straightColour;

// The pixels a resample reads along one axis, for the work a row is charged.
uint64_t
tapsPerPixel(const Resampler::FilterSpec& filter)
{
    const uint64_t taps = (uint64_t)std::max(Resampler::filterTaps(filter), 1);

    return taps * taps;
}

// A float as its exact bits, for a cache key.
std::string
exactKey(double v)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%a|", v);

    return std::string(buf);
}

#ifdef NATRON_HAVE_GPU
// Mirrors EdgeSmearParams in Kernels/edgesmear.slang.
struct EdgeSmearGpuParams {
    int32_t extX1 = 0;
    int32_t extY1 = 0;
    uint32_t extWidth = 0;
    uint32_t extHeight = 0;
    uint32_t flags = 0;
    uint32_t bandFirstRow = 0;
    uint32_t filter = 0;
    int32_t lobes = 0;
    float B = 0.f;
    float C = 0.f;
    int32_t srcX1 = 0;
    int32_t srcY1 = 0;
    int32_t srcX2 = 0;
    int32_t srcY2 = 0;
    uint32_t srcOffset = 0;
    uint32_t srcStride = 0;
    uint32_t srcChannels = 0;
    uint32_t bandFirstCol = 0;
    uint32_t pad1 = 0;
    uint32_t pad2 = 0;
};
static_assert(sizeof(EdgeSmearGpuParams) == 80);

// Mirrored in Kernels/edgesmear.slang.
const uint32_t kSmearFlagSourcePremultiplied = 1;
const uint32_t kSmearFlagClamp = 2;
const uint32_t kSmearFlagJacobian = 4;

// The workgroup height of edgesmear_sample, which a band of rows is a multiple of.
const uint32_t kSampleRowsPerWorkgroup = 8;

// Every kernel of Kernels/edgesmear.slang binds these, in this order.
struct EdgeSmearGpuBuffers {
    const gpu::GpuBuffer* source = nullptr;
    const gpu::GpuBuffer* weights = nullptr;
    const gpu::GpuBuffer* in = nullptr;
    const gpu::GpuBuffer* clean = nullptr;
    const gpu::GpuBuffer* out = nullptr;
};

bool
dispatchEdgeSmear(gpu::GpuRecordContext& ctx,
                  gpu::GpuKernelId kernel,
                  const EdgeSmearGpuBuffers& b,
                  const EdgeSmearGpuParams& p,
                  uint32_t width,
                  uint32_t height)
{
    if (!width || !height) {
        return true;
    }

    return (bool)ctx.dispatch(kernel, { b.source, b.weights, b.in, b.clean, b.out }, p, { width, height, 1 });
}

// Records renderOp()'s colour output into io.filtered over io.output: EdgeFillKit's weights over
// the whole extent (io.domain, the scratch rect the whole-extent gather sizes), EdgePush's fill of
// the coordinates and of the colour and the clean plate, also over the whole extent, then the
// resampling over the output's part of the extent and the composite. Three
// buffers of EdgePushFill::kGpuBufferFloats floats a pixel take turns: the seeds, the coordinates
// and the colour fill, then the clean plate and the smear. Without four processed channels, or
// with no overlap of the extent, the source passes through as on the CPU.
StatusEnum
recordEdgeSmearGpu(const PassGpuIO& io,
                   const EdgeFillParams& fill,
                   const std::array<double, 3>& luma,
                   double erodeX,
                   double erodeY,
                   float seamSpread,
                   const Resampler::FilterSpec& filter,
                   bool clamp,
                   bool matteConnected)
{
    gpu::GpuRecordContext& ctx = io.context;
    const RectI& extent = io.domain;
    RectI overlap;
    const bool fills = (io.nComps == kNPlanes) && io.channels.all() && !PassExec::isEmptyRect(extent) && PassExec::intersectRects(io.output, extent, &overlap) && !PassExec::isEmptyRect(overlap);

    EdgePushGpu::Params p;
    p.seamSpread = seamSpread;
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
    if ((pixels * EdgePushFill::kGpuBufferFloats > UINT32_MAX) || (extent.width() > EdgePushGpu::kMaxSide) || (extent.height() > EdgePushGpu::kMaxSide)) {
        return eStatusFailed;
    }
    gpu::GpuBuffer* weights = nullptr;
    if (!ctx.scratch((VkDeviceSize)pixels * sizeof(float), weights) || !weights) {
        return eStatusFailed;
    }
    const GpuImageView matte = (kEdgeSmearInputMatte < (int)io.inputs.size()) ? io.inputs[kEdgeSmearInputMatte] : GpuImageView();
    if (!EdgeFillKit::recordWeightsGpu(ctx, fill, luma.data(), extent, io.source, kAlphaPlane, matte, *weights, erodeX, erodeY, matteConnected)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();

    gpu::GpuBuffer* seeds = nullptr;
    gpu::GpuBuffer* coords = nullptr;
    gpu::GpuBuffer* colours = nullptr;
    for (gpu::GpuBuffer** buffer : { &seeds, &coords, &colours }) {
        if (!ctx.scratch((VkDeviceSize)pixels * EdgePushFill::kGpuBufferFloats * sizeof(float), *buffer) || !*buffer) {
            return eStatusFailed;
        }
    }

    p.inWidth = p.extWidth;
    p.inHeight = p.extHeight;
    p.outWidth = p.extWidth;
    p.outHeight = p.extHeight;
    b.weights = weights;

    EdgeSmearGpuParams s;
    s.extX1 = p.extX1;
    s.extY1 = p.extY1;
    s.extWidth = p.extWidth;
    s.extHeight = p.extHeight;
    const bool jacobian = (filter.filter != Resampler::eFilterImpulse);
    s.flags = (fill.sourcePremultiplied ? kSmearFlagSourcePremultiplied : 0u) | ((clamp && Resampler::filterHonoursClamp(filter.filter)) ? kSmearFlagClamp : 0u) | (jacobian ? kSmearFlagJacobian : 0u);
    s.filter = (uint32_t)filter.filter;
    s.lobes = filter.lobes;
    s.B = (float)filter.B;
    s.C = (float)filter.C;
    s.srcX1 = p.srcX1;
    s.srcY1 = p.srcY1;
    s.srcX2 = p.srcX2;
    s.srcY2 = p.srcY2;
    s.srcOffset = p.srcOffset;
    s.srcStride = p.srcStride;
    s.srcChannels = p.srcChannels;
    EdgeSmearGpuBuffers sb;
    sb.source = b.source;
    sb.weights = weights;
    sb.clean = flags;

    // The nearest seeds; the coordinates of each pixel's seed with their distances, and their blur,
    // which ends in coords; the colours of the seeds and their blur, which ends in colours.
    b.in = flags;
    if (!EdgePushGpu::recordSeeds(ctx, b, p, coords, seeds)) {
        return eStatusFailed;
    }
    sb.in = seeds;
    sb.out = coords;
    if (!dispatchEdgeSmear(ctx, gpu::GpuKernelId::edgesmear_resolve, sb, s, s.extWidth, s.extHeight)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();
    if (!EdgePushGpu::recordSpread(ctx, b, p, coords, colours)) {
        return eStatusFailed;
    }
    b.in = seeds;
    b.out = colours;
    if (!EdgePushGpu::dispatch(ctx, gpu::GpuKernelId::edgepush_resolve, b, p, p.extWidth, p.extHeight)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();
    if (!EdgePushGpu::recordSpread(ctx, b, p, colours, seeds)) {
        return eStatusFailed;
    }

    // The clean plate, in seeds.
    sb.in = colours;
    sb.out = seeds;
    if (!dispatchEdgeSmear(ctx, gpu::GpuKernelId::edgesmear_clean, sb, s, s.extWidth, s.extHeight)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();

    // Only the pixels of the output are resampled; the coordinates and the clean plate they read
    // cover the whole extent. A resample reads up to the filter's taps squared a pixel, so it runs as
    // bands of whole workgroup rows, each sized to hold about batchWork() of those reads, which an
    // abort can fall between. A pixel's sample reads only the coordinates and the clean plate, so
    // banding does not change a result.
    const uint32_t sampleX = (uint32_t)(overlap.x1 - extent.x1);
    const uint32_t sampleY = (uint32_t)(overlap.y1 - extent.y1);
    const uint32_t sampleWidth = (uint32_t)overlap.width();
    const uint32_t sampleHeight = (uint32_t)overlap.height();
    const uint64_t taps = tapsPerPixel(filter);
    const uint64_t fitting = std::min<uint64_t>(ctx.batchWork() / std::max<uint64_t>((uint64_t)sampleWidth * taps, 1), sampleHeight);
    const uint32_t bandRows = std::max((uint32_t)fitting / kSampleRowsPerWorkgroup, 1u) * kSampleRowsPerWorkgroup;
    sb.in = coords;
    sb.clean = seeds;
    sb.out = colours;
    for (uint32_t first = 0; first < sampleHeight; first += bandRows) {
        const uint32_t rows = std::min(bandRows, sampleHeight - first);
        EdgeSmearGpuParams band = s;
        band.bandFirstCol = sampleX;
        band.bandFirstRow = sampleY + first;
        if (!dispatchEdgeSmear(ctx, gpu::GpuKernelId::edgesmear_sample, sb, band, sampleWidth, rows)) {
            return eStatusFailed;
        }
        ctx.computeBarrier();
        if (!ctx.chargeWork((uint64_t)sampleWidth * rows * taps)) {
            return eStatusFailed;
        }
    }

    EdgePushGpu::Params composite = p;
    composite.flags |= EdgePushGpu::kFlagFill;
    composite.outWidth = (uint32_t)io.output.width();
    composite.outHeight = (uint32_t)io.output.height();
    b.in = colours;
    b.out = io.filtered.buffer;

    return EdgePushGpu::dispatch(ctx, gpu::GpuKernelId::edgepush_composite, b, composite, composite.outWidth, composite.outHeight) ? eStatusOK : eStatusFailed;
} // recordEdgeSmearGpu
#endif // NATRON_HAVE_GPU
} // anonymous namespace

bool
EdgeSmearFill::compute(const EdgeFillParams& params,
                       const double luma[3],
                       const EdgeFillMatte* matte,
                       const RectI& extent,
                       const float* source,
                       double erodeX,
                       double erodeY,
                       const Resampler::FilterSpec& filter,
                       bool clamp,
                       int nThreads,
                       RenderCancellation& cancel,
                       std::vector<float>* result,
                       float seamSpread)
{
    const int width = extent.width();
    const int height = extent.height();

    result->clear();
    if ((width <= 0) || (height <= 0)) {
        return !cancel.check();
    }
    const std::size_t n = (std::size_t)width * (std::size_t)height;
    const float* alpha = source + (std::size_t)kAlphaPlane * n;
    const bool premultiplied = params.sourcePremultiplied;
    std::vector<float> weights;

    if (!EdgeFillKit::computeWeights(params, luma, extent, alpha, matte, &weights, erodeX, erodeY, nThreads, cancel)) {
        return false;
    }
    std::vector<uint32_t> seeds;
    if (!EdgePushFill::nearestSeeds(weights, width, height, &seeds, nThreads, cancel)) {
        return false;
    }

    // The seed's colour and its coordinates within the extent, filled and blurred alike.
    std::vector<float> planes[kSmearChannels];
    const uint32_t w32 = (uint32_t)width;
    if (!EdgePushFill::fillFromSeeds<kSmearChannels>(seeds, width, height, [source, alpha, n, premultiplied, w32](uint32_t s, float* values) {
            for (int p = 0; p < kAlphaPlane; ++p) {
                values[p] = straightColour(source[(std::size_t)p * n + s], alpha[s], premultiplied);
            }
            values[kCoordXPlane] = (float)(s % w32);
            values[kCoordYPlane] = (float)(s / w32); }, seamSpread, planes, nThreads, cancel)) {
        return false;
    }

    // The clean plate, interleaved, and the coordinates moved to the centres of the pixels they name.
    std::vector<float> clean(n * kAlphaPlane);
    float* coordX = planes[kCoordXPlane].data();
    float* coordY = planes[kCoordYPlane].data();
    if (!EdgeFillKit::forEachRow(height, (std::size_t)width * kSmearChannels, nThreads, cancel, [&](int y) {
            const std::size_t end = (std::size_t)(y + 1) * width;
            for (std::size_t i = (std::size_t)y * width; i < end; ++i) {
                const float w = weights[i];
                for (int p = 0; p < kAlphaPlane; ++p) {
                    float v;
                    if (w >= 1.f) {
                        v = straightColour(source[(std::size_t)p * n + i], alpha[i], premultiplied);
                    } else if (w > 0.f) {
                        v = w * straightColour(source[(std::size_t)p * n + i], alpha[i], premultiplied) + (1.f - w) * planes[p][i];
                    } else {
                        v = planes[p][i];
                    }
                    clean[i * kAlphaPlane + p] = v;
                }
                coordX[i] = coordX[i] + 0.5f;
                coordY[i] = coordY[i] + 0.5f;
            }
        })) {
        return false;
    }

    result->resize(n * kNPlanes);
    float* out = result->data();
    std::copy(weights.begin(), weights.end(), out);
    const RectI domain(0, 0, width, height);
    const Resampler::SourceImage plate(clean.data(), domain, kAlphaPlane);
    const bool jacobians = (filter.filter != Resampler::eFilterImpulse);

    // Each row reads only the coordinates and the clean plate, so it is the same however the rows
    // are shared out.
    return EdgeFillKit::forEachRow(height, (std::size_t)width * tapsPerPixel(filter), nThreads, cancel, [&](int y) {
        const std::size_t first = (std::size_t)y * width;
        for (int p = 0; p < kAlphaPlane; ++p) {
            float* dst = out + (std::size_t)(p + 1) * n + first;
            for (int x = 0; x < width; ++x) {
                dst[x] = clean[(first + x) * kAlphaPlane + p];
            }
        }
        std::vector<float> jacobian;
        if (jacobians) {
            jacobian.resize((std::size_t)4 * width);
            const float* prevX = (y > 0) ? (coordX + first - width) : nullptr;
            const float* prevY = (y > 0) ? (coordY + first - width) : nullptr;
            const float* nextX = (y + 1 < height) ? (coordX + first + width) : nullptr;
            const float* nextY = (y + 1 < height) ? (coordY + first + width) : nullptr;
            Resampler::coordJacobians(prevX, coordX + first, nextX, prevY, coordY + first, nextY, width, jacobian.data());
        }
        std::vector<float> sampled;
        int x = 0;
        while (x < width) {
            if (weights[first + x] >= 1.f) {
                ++x;
                continue;
            }
            int end = x;
            while ((end < width) && (weights[first + end] < 1.f)) {
                ++end;
            }
            const int count = end - x;
            sampled.resize((std::size_t)count * kAlphaPlane);
            Resampler::resampleRowFromCoords(plate, coordX + first + x, coordY + first + x, jacobians ? (jacobian.data() + (std::size_t)4 * x) : nullptr, count, filter, clamp, EdgeMode::Stretch, Resampler::eWrapClamp, Resampler::eWrapClamp, sampled.data(), kAlphaPlane, &domain);
            for (int p = 0; p < kAlphaPlane; ++p) {
                float* dst = out + (std::size_t)(p + 1) * n + first + x;
                for (int i = 0; i < count; ++i) {
                    dst[i] = sampled[(std::size_t)i * kAlphaPlane + p];
                }
            }
            x = end;
        }
    });
} // EdgeSmearFill::compute

void
EdgeSmearOp::createKnobs(KnobHolder* holder,
                         const KnobPagePtr& page)
{
    this->holder = holder;
    fillKnobs.createMatteKnobs(holder, page);

    KnobChoicePtr filterKnob = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr(kResamplerParamFilterTypeLabel));
    filterKnob->setName(kResamplerParamFilterType);
    filterKnob->setHintToolTip(EffectInstance::tr("The filter the clean plate is resampled with at the smeared positions. Some filters may produce values outside of the initial range (*) or modify the values even if there is no movement (+)."));
    {
        const std::vector<Resampler::ChoiceOption>& filters = Resampler::filterOptions();
        std::vector<ChoiceOption> options;
        for (std::size_t i = 0; i < filters.size(); ++i) {
            options.push_back(ChoiceOption(filters[i].id, filters[i].label, filters[i].hint));
        }
        filterKnob->populateChoices(options);
    }
    filterKnob->setDefaultValue((int)Resampler::eFilterCubic);
    filterKnob->setAddNewLine(false);
    filterKnob->setSpacingBetweenItems(1);
    page->addKnob(filterKnob);
    filter = filterKnob;

    KnobBoolPtr clampKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr(kResamplerParamFilterClampLabel));
    clampKnob->setName(kResamplerParamFilterClamp);
    clampKnob->setHintToolTip(EffectInstance::tr(kResamplerParamFilterClampHint));
    clampKnob->setDefaultValue(false);
    clampKnob->setAddNewLine(false);
    clampKnob->setSpacingBetweenItems(1);
    page->addKnob(clampKnob);
    clamp = clampKnob;

    filterKnobs.create(holder, page, filterKnob, clampKnob);

    fillKnobs.createFillExtentKnob(holder, page);
    fillKnobs.createOutputKnobs(holder, page);
}

EdgeSmearOp::Params
EdgeSmearOp::bake(const KnobReader& reader) const
{
    Params params;

    params.fill = fillKnobs.read(reader);
    params.filter = filterKnobs.read(reader);
    params.clamp = reader.value(clamp);

    return params;
}

bool
EdgeSmearOp::isIdentity(const Params& /*params*/,
                        const PassContext& /*context*/) const
{
    return false;
}

PassList
EdgeSmearOp::passes(const Params& params,
                    const PassContext& context) const
{
    PassList list = EdgePushFill::wholeExtentPasses();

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
    // does not read. Each of the three fill buffers, eight floats a pixel of the whole fill extent,
    // is the largest buffer the recorder allocates; an extent the device cannot bind renders on the
    // CPU.
    list.gpuAccepts = [erodes, node](const GpuQuery& query) {
        if (!erodes || !query.plane.isColorLayer()) {
            return false;
        }
        // Reading the region of definition does not change the node.
        EffectInstance* effect = const_cast<EffectInstance*>(dynamic_cast<const EffectInstance*>(node));
        RectI extent;

        return effect && EdgeFillKit::fillExtentPixels(*effect, query.time, query.view, query.mappedScale, &extent) && (extent.width() <= EdgePushGpu::kMaxSide) && (extent.height() <= EdgePushGpu::kMaxSide) && wholeFrameFitsGpu(extent, EdgePushFill::kGpuBufferFloats, query.maxScratchBytes);
    };
    const EdgeFillParams fill = params.fill;
    const Resampler::FilterSpec spec = params.filter;
    const bool clampOn = params.clamp;
    const float seamSpread = EdgePushFill::seamSpread();
    // Whether the Matte input is connected, which a view with no pixels cannot tell from a missing one.
    const EffectInstance* matteEffect = dynamic_cast<const EffectInstance*>(node);
    const bool matteConnected = matteEffect && (matteEffect->getInput(kEdgeSmearInputMatte) != nullptr);
    list.gpu = [fill, luma, erodeX, erodeY, seamSpread, spec, clampOn, matteConnected](const PassGpuIO& io) {
        return recordEdgeSmearGpu(io, fill, luma, erodeX, erodeY, seamSpread, spec, clampOn, matteConnected);
    };
#else
    Q_UNUSED(context);
#endif

    return list;
}

std::optional<GpuWeight>
EdgeSmearOp::gpuWeight(const Params& /*params*/,
                       const PassContext& /*context*/) const
{
    return GpuWeight::filter(kGpuFilterWeightCap);
}

EdgeSmear::EdgeSmear(NodePtr node)
    : ImageNode<EdgeSmearOp>(node)
    , _fill(kEdgeSmearFillCache, kFillCacheCapacity)
{
    _fill.setOnAbandonedResult(wholeFrameRerenderViewers(this));
}

void
EdgeSmear::purgeCaches()
{
    _fill.clear();
}

EdgeSmear::~EdgeSmear()
{
}

void
EdgeSmear::initializeKnobs()
{
    ImageNode<EdgeSmearOp>::initializeKnobs();
    NodePtr node = getNode();
    const KnobLayerSelectPtr maskLayer = op().fillKnobs.edgeMaskLayer.lock();
    if (node && maskLayer) {
        node->declareLayerKnob(maskLayer, -1, LayerKnobSpec::eRoleTarget);
    }
    op().filterKnobs.updateVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
}

bool
EdgeSmear::knobChanged(KnobI* k,
                       ValueChangedReasonEnum reason,
                       ViewSpec view,
                       double time,
                       bool originatedFromMainThread)
{
    KnobChoicePtr filterKnob = op().filter.lock();
    if (filterKnob && (k == filterKnob.get())) {
        op().filterKnobs.updateVisibility(time, (view.isAll() || view.isCurrent()) ? ViewIdx(0) : ViewIdx(view));

        return true;
    }

    return ImageNode<EdgeSmearOp>::knobChanged(k, reason, view, time, originatedFromMainThread);
}

void
EdgeSmear::onKnobsLoaded()
{
    op().filterKnobs.updateVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
}

void
EdgeSmear::addProducedPlanes(double time,
                             ViewIdx view,
                             std::list<ImageLayerDesc>* planes)
{
    ImageLayerDesc layer;

    if (op().fillKnobs.resolveEdgeMaskLayer(*this, getSourceInput(), time, view, &layer)) {
        planes->push_back(layer);
    }
}

void
EdgeSmear::getRegionsOfInterest(double time,
                                const RenderScale& scale,
                                const RectD& outputRoD,
                                const RectD& renderWindow,
                                ViewIdx view,
                                RoIMap* ret)
{
    ImageNode<EdgeSmearOp>::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    const EdgeSmearParams params = op().bake(KnobReader(time, view));
    EdgeFillKit::wholeExtentRegionsOfInterest(*this, getSourceInput(), kEdgeSmearInputMatte, edgeFillMatteReadsInput(params.fill.matte), outputRoD, renderWindow, ret);
}

bool
EdgeSmear::opPassesInputLayer(int inputNb,
                              const ImageLayerDesc& plane,
                              double time,
                              ViewIdx view,
                              ImageLayerDesc* layer) const
{
    if (inputNb != kEdgeSmearInputMatte) {
        *layer = plane;

        return true;
    }

    // Resolving only reads knobs and the inputs' layers.
    return const_cast<EdgeSmear*>(this)->resolveInputPlaneForRender(kEdgeSmearInputMatte, time, view, layer, NULL);
}

RectI
EdgeSmear::opPassesInputRoI(int inputNb,
                            double /*time*/,
                            ViewIdx /*view*/,
                            const RectI& outputRect,
                            const RenderScale& /*scale*/) const
{
    if (inputNb != kEdgeSmearInputMatte) {
        return outputRect;
    }

    return EdgeFillKit::wholeExtentInputRoI(outputRect);
}

bool
EdgeSmear::clipRegionOfDefinition(double time,
                                  const RenderScale& scale,
                                  ViewIdx view,
                                  const EffectInstancePtr& /*source*/,
                                  const RectI& /*srcRoD*/,
                                  RectI* rod)
{
    const EdgeSmearParams params = op().bake(KnobReader(time, view));

    return EdgeFillKit::joinFillExtent(*this, params.fill.fillExtent, scale, rod);
}

StatusEnum
EdgeSmear::renderOp(const RenderActionArgs& args,
                    const StagePlan& plan)
{
    const int sourceInput = plan.sourceInput;
    RectI sourceFrame;
    const bool hasFrame = wholeFramePixels(*this, sourceInput, args.time, args.view, args.mappedScale, &sourceFrame);
    if (!hasFrame && wholeFrameSourceIsInfinite(*this, sourceInput, args.time, args.view)) {
        return eStatusFailed;
    }

    const EdgeSmearParams params = op().bake(KnobReader(args.time, args.view));
    RectI extent;
    if (!passScratchRect(*this, plan, EdgePushFill::wholeExtentPasses(), args.roi, args.time, args.mappedScale, args.view, &extent)) {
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

    const PassContext context = getPassContext(args.time, args.view, args.mappedScale);
    double erodeX = 0.;
    double erodeY = 0.;
    EdgeFillKit::erodeRadii(params.fill, context.scale, context.pixelAspectRatio, &erodeX, &erodeY);
    std::array<double, 3> luma;
    EdgeFillKit::workingLuma(getApp(), luma.data());

    ImageLayerDesc sourceLayer;
    const bool hasSource = EdgeFillKit::sourceColourLayer(*this, sourceInput, args.time, args.view, &sourceLayer);
    const EffectInstancePtr matteInput = getInput(kEdgeSmearInputMatte);
    const bool readsMatte = edgeFillMatteReadsInput(params.fill.matte) && matteInput;

    // The effect's hash covers the knobs and the source's; the Matte, the working luma, the scaled
    // erosion and the filter as read are keyed as well, so that no change to what the smear reads
    // finds a stale one.
    std::string extra = std::to_string(matteInput ? matteInput->getRenderHash() : 0) + '|';
    for (double l : luma) {
        extra += exactKey(l);
    }
    const float seamSpread = EdgePushFill::seamSpread();
    extra += exactKey(erodeX) + exactKey(erodeY) + exactKey(seamSpread);
    extra += std::to_string((int)params.filter.filter) + '|' + std::to_string(params.filter.lobes) + '|' + exactKey(params.filter.B) + exactKey(params.filter.C) + (params.clamp ? "c" : "n");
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
            if (resolveInputPlaneForRender(kEdgeSmearInputMatte, args.time, args.view, &layer, NULL)) {
                RectI roiPixel;
                const ImagePtr image = getImage(kEdgeSmearInputMatte, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roiPixel);
                matte = EdgeFillMatte::fromImage(image, extent);
            }
        }
        if (cancel.check() || (src && !PassExec::isFloatImage(src))) {
            return WholeFrameCache::Job();
        }

        std::shared_ptr<std::vector<float>> source = std::make_shared<std::vector<float>>();
        if (!EdgePushFill::readSourcePlanes(src, extent, nThreads, cancel, source.get())) {
            return WholeFrameCache::Job();
        }

        const EdgeFillParams fill = params.fill;
        const Resampler::FilterSpec filter = params.filter;
        const bool clamp = params.clamp;
        return [source, matte, fill, luma, extent, erodeX, erodeY, filter, clamp, seamSpread](const WholeFrameCache::Cancelled& jobCancelled) -> WholeFrameCache::Result {
            RenderCancellation jobCancel(jobCancelled);
            std::shared_ptr<std::vector<float>> result = std::make_shared<std::vector<float>>();
            if (!EdgeSmearFill::compute(fill, luma.data(), matte.get(), extent, source->data(), erodeX, erodeY, filter, clamp, wholeFrameJobThreads(), jobCancel, result.get(), seamSpread)) {
                return WholeFrameCache::Result();
            }

            return result;
        };
    });
    if (!filled) {
        return eStatusFailed;
    }

    StatusEnum status = colourArgs.outputLayers.empty() ? eStatusOK : (needsFill ? runPassesCpu(*this, plan, colourArgs, EdgePushFill::compositePasses(params.fill, filled, extent)) : runPassesCpu(*this, plan, colourArgs, EdgePushFill::compositePasses(params.fill)));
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
} // EdgeSmear::renderOp

NATRON_NAMESPACE_EXIT
