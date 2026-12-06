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

#include "EdgeDetail.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <utility>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/GpuWeight.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/BlurKernels.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Filter/EdgePush.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectD.h"

#ifdef NATRON_HAVE_GPU
#include <span>

#include "Engine/Gpu/GpuBlur.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Nodes/Image/GpuRender.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
const int kNPlanes = 4;
const int kColourPlanes = 3;
const int kAlphaPlane = 3;

// The size Blur's FIR Gaussian takes is 2.4 standard deviations.
const double kBlurSizePerSigma = 2.4;

// Sizes past any image, so that the conversions to int stay defined.
const double kMaxSizePixels = (double)(1 << 24);

using EdgePushFill::straightColour;

// The detail to add, a red, a green then a blue plane over extent, rows from the bottom.
using DetailPlanes = std::shared_ptr<const std::vector<float>>;

// Each colour channel straight plus its detail, premultiplied again with premultiplyOutput; the
// alpha is the source's. Without detail, or unless the four channels are processed, the source
// passes through.
std::function<PassRowFn(const PassScratch&)>
detailWorker(bool sourcePremultiplied,
             bool premultiplyOutput,
             const DetailPlanes& detail,
             const RectI& extent)
{
    return [sourcePremultiplied, premultiplyOutput, detail, extent](const PassScratch& scratch) -> PassRowFn {
        return [&scratch, sourcePremultiplied, premultiplyOutput, detail, extent](int row) {
            if ((scratch.nPlanes != kNPlanes) || !detail || detail->empty()) {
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

            for (int p = 0; p < kColourPlanes; ++p) {
                float* colour = scratch.plane(0, p) + offset;
                const float* add = detail->data() + (std::size_t)p * extentPixels + at;
                for (int i = 0; i < n; ++i) {
                    const float v = straightColour(colour[i], alpha[i], sourcePremultiplied) + add[i];
                    colour[i] = premultiplyOutput ? (v * alpha[i]) : v;
                }
            }
        };
    };
}

PassList
detailPasses(const EdgeDetailParams& params,
             const DetailPlanes& detail = DetailPlanes(),
             const RectI& extent = RectI(0, 0, 0, 0))
{
    PassList list;
    // Past the source its colour and alpha are 0, and the scratch is the window within the region
    // of definition, the source's.
    list.edgeMode = EdgeMode::Black;
    list.clipToRegion = true;
    list.scratchSlots = 1;
    list.resultSlot = 0;
    list.passes.push_back(Pass::point(false /*perPlane*/, detailWorker(params.sourcePremultiplied, params.premultiplyOutput, detail, extent)));

    return list;
}

int
grownCoord(int v,
           int by)
{
    return (int)std::min<int64_t>(std::max<int64_t>((int64_t)v + (int64_t)by, INT_MIN), INT_MAX);
}

RectI
grownRect(const RectI& r,
          int byX,
          int byY)
{
    return RectI(grownCoord(r.x1, -byX), grownCoord(r.y1, -byY), grownCoord(r.x2, byX), grownCoord(r.y2, byY));
}

bool
readsMaskInput(EdgeDetailMaskSource source)
{
    return (source == EdgeDetailMaskSource::MaskAlpha) || (source == EdgeDetailMaskSource::MaskLuminance);
}

// The straight colour of the Original over domain minus its FIR Gaussian, which repeats the
// domain's edge past it: the domain is the window grown by the radius, cut to the Original's
// region, so only that region's own edge is ever repeated, whatever the tiling.
bool
highPass(const ImagePtr& original,
         const RectI& domain,
         bool originalPremultiplied,
         const EdgeDetailGeometry& g,
         int nThreads,
         RenderCancellation& cancel,
         std::vector<float>* detail)
{
    std::vector<float> planes;
    if (!EdgePushFill::readSourcePlanes(original, domain, nThreads, cancel, &planes)) {
        return false;
    }
    const int width = domain.width();
    const int height = domain.height();
    const std::size_t n = (std::size_t)width * (std::size_t)height;
    const float* alpha = planes.data() + (std::size_t)kAlphaPlane * n;

    if (!EdgeFillKit::forEachRow(height, (std::size_t)width, nThreads, cancel, [&](int row) {
            const std::size_t first = (std::size_t)row * width;
            for (int p = 0; p < kColourPlanes; ++p) {
                float* colour = planes.data() + (std::size_t)p * n + first;
                for (int i = 0; i < width; ++i) {
                    colour[i] = straightColour(colour[i], alpha[first + i], originalPremultiplied);
                }
            }
        })) {
        return false;
    }

    detail->assign(planes.begin(), planes.begin() + (std::ptrdiff_t)(n * kColourPlanes));
    std::vector<float> blurred(planes.begin(), planes.begin() + (std::ptrdiff_t)(n * kColourPlanes));
    if (g.radiusX > 0) {
        const BlurKernels::LineFilter filterX = BlurKernels::LineFilter::firGaussian(g.sigmaX, 0, EdgeMode::Stretch);
        if (!EdgeFillKit::forEachRow(height * kColourPlanes, (std::size_t)width, nThreads, cancel, [&](int line) {
                BlurKernels::LineScratch scratch;
                filterX.apply(blurred.data() + (std::size_t)line * width, width, 1, scratch);
            })) {
            return false;
        }
    }
    if (g.radiusY > 0) {
        const BlurKernels::LineFilter filterY = BlurKernels::LineFilter::firGaussian(g.sigmaY, 0, EdgeMode::Stretch);
        const int block = BlurKernels::LineFilter::kColumnBlock;
        const int nBlocks = (width + block - 1) / block;
        if (!EdgeFillKit::forEachRow(nBlocks * kColourPlanes, (std::size_t)height * block, nThreads, cancel, [&](int line) {
                const int p = line / nBlocks;
                const int c0 = (line % nBlocks) * block;
                BlurKernels::LineScratch scratch;
                filterY.applyColumns(blurred.data() + (std::size_t)p * n + c0, height, width, std::min(block, width - c0), scratch);
            })) {
            return false;
        }
    }

    for (std::size_t i = 0; i < detail->size(); ++i) {
        (*detail)[i] -= blurred[i];
    }

    return true;
} // highPass

#ifdef NATRON_HAVE_GPU
// Mirrors EdgeDetailParams in Kernels/edgedetail.slang.
struct EdgeDetailGpuParams {
    int32_t domX1 = 0;
    int32_t domY1 = 0;
    uint32_t domWidth = 0;
    uint32_t domHeight = 0;
    uint32_t flags = 0;
    float amount = 0.f;
    float lumaR = 0.f;
    float lumaG = 0.f;
    float lumaB = 0.f;
    uint32_t bandFirstRow = 0;
    int32_t srcX1 = 0;
    int32_t srcY1 = 0;
    int32_t srcX2 = 0;
    int32_t srcY2 = 0;
    uint32_t srcOffset = 0;
    uint32_t srcStride = 0;
    uint32_t srcChannels = 0;
    int32_t maskX1 = 0;
    int32_t maskY1 = 0;
    int32_t maskX2 = 0;
    int32_t maskY2 = 0;
    uint32_t maskOffset = 0;
    uint32_t maskStride = 0;
    uint32_t maskChannels = 0;
    uint32_t maskComp = 0;
    int32_t outX1 = 0;
    int32_t outY1 = 0;
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    uint32_t dstOffset = 0;
    uint32_t dstStride = 0;
    uint32_t dstChannels = 0;
};
static_assert(sizeof(EdgeDetailGpuParams) == 128);

// Mirrored in Kernels/edgedetail.slang.
const uint32_t kDetailFlagSourcePremultiplied = 1;
const uint32_t kDetailFlagOriginalPremultiplied = 2;
const uint32_t kDetailFlagPremultiplyOutput = 4;
const uint32_t kDetailFlagPassThrough = 8;
const uint32_t kDetailFlagHasDetail = 16;
const uint32_t kDetailFlagMaskInput = 32;
const uint32_t kDetailFlagMaskLuminance = 64;

// The workgroup height of both kernels, which a band of rows is a multiple of.
const uint32_t kRowsPerWorkgroup = 8;

// What the recorder needs of the params and the node, resolved when the pass list is built.
struct EdgeDetailGpuPlan {
    bool restores = false;
    EdgeDetailMaskSource maskSource = EdgeDetailMaskSource::SourceLayer;
    bool sourcePremultiplied = false;
    bool originalPremultiplied = false;
    bool premultiplyOutput = false;
    float amount = 0.f;
    std::array<double, 3> luma = { 0., 0., 0. };
    // With the Source Layer mask source, the Source's layer holding the mask and its channel.
    ImageLayerDesc maskLayer;
    int maskChannel = -1;
    int radiusX = 0;
    int radiusY = 0;
    std::vector<float> weightsX;
    std::vector<float> weightsY;
};

// Both kernels of Kernels/edgedetail.slang bind these, in this order.
struct EdgeDetailGpuBuffers {
    const gpu::GpuBuffer* source = nullptr;
    const gpu::GpuBuffer* mask = nullptr;
    const gpu::GpuBuffer* plate = nullptr;
    const gpu::GpuBuffer* blurred = nullptr;
    const gpu::GpuBuffer* out = nullptr;
};

bool
dispatchEdgeDetail(gpu::GpuRecordContext& ctx,
                   gpu::GpuKernelId kernel,
                   const EdgeDetailGpuBuffers& b,
                   const EdgeDetailGpuParams& p,
                   uint32_t width,
                   uint32_t height)
{
    if (!width || !height) {
        return true;
    }

    return (bool)ctx.dispatch(kernel, { b.source, b.mask, b.plate, b.blurred, b.out }, p, { width, height, 1 });
}

// The rect, first float, row stride and component count of view, which reads 0 past its bounds;
// all 0 for a view without pixels.
struct GpuViewFields {
    RectI bounds;
    uint32_t offset = 0;
    uint32_t stride = 0;
    uint32_t channels = 0;
};

bool
gpuViewFields(const GpuImageView& view,
              GpuViewFields* fields)
{
    *fields = GpuViewFields();
    fields->bounds = RectI(0, 0, 0, 0);
    if (!EdgeFillKit::gpuViewHasPixels(view)) {
        return true;
    }
    if (!EdgeFillKit::gpuViewFloatIndex(view, view.bounds.x1, view.bounds.y1, &fields->offset)) {
        return false;
    }
    fields->bounds = view.bounds;
    fields->stride = (uint32_t)view.rowStrideFloats;
    fields->channels = (uint32_t)view.nComps;

    return true;
}

void
setGpuSource(const GpuViewFields& f,
             EdgeDetailGpuParams* p)
{
    p->srcX1 = f.bounds.x1;
    p->srcY1 = f.bounds.y1;
    p->srcX2 = f.bounds.x2;
    p->srcY2 = f.bounds.y2;
    p->srcOffset = f.offset;
    p->srcStride = f.stride;
    p->srcChannels = f.channels;
}

void
setGpuMask(const GpuViewFields& f,
           EdgeDetailGpuParams* p)
{
    p->maskX1 = f.bounds.x1;
    p->maskY1 = f.bounds.y1;
    p->maskX2 = f.bounds.x2;
    p->maskY2 = f.bounds.y2;
    p->maskOffset = f.offset;
    p->maskStride = f.stride;
    p->maskChannels = f.channels;
}

// Records renderOp()'s output into io.filtered over io.output: the Original's straight plate over
// the detail domain, the output grown by the Gaussian's radius and cut to the Original's region of
// definition, which io's inputs are already cropped to; its FIR Gaussian, which repeats the
// domain's edge past it as the CPU's does; then the composite of the Source with the masked
// detail. Without four processed channels, or with nothing to restore, the source passes through
// as on the CPU. Every dispatch covers bands of rows sized to about batchWork(), which an abort
// can fall between.
StatusEnum
recordEdgeDetailGpu(const PassGpuIO& io,
                    const EdgeDetailGpuPlan& plan)
{
    gpu::GpuRecordContext& ctx = io.context;
    const RectI& domain = io.domain;
    const bool composites = plan.restores && (io.nComps == kNPlanes) && io.channels.all() && !PassExec::isEmptyRect(domain) && domain.contains(io.output);

    if (!EdgeFillKit::gpuViewHasPixels(io.filtered) || !io.filtered.bounds.contains(io.output) || PassExec::isEmptyRect(io.output)) {
        return eStatusFailed;
    }

    gpu::GpuBuffer* dummy = nullptr;
    const std::vector<uint32_t> zero(1, 0u);
    if (!ctx.scratch((VkDeviceSize)zero.size() * sizeof(uint32_t), dummy) || !dummy || !ctx.updateBuffer(*dummy, 0, std::as_bytes(std::span<const uint32_t>(zero.data(), zero.size())))) {
        return eStatusFailed;
    }

    EdgeDetailGpuParams p;
    p.flags = (plan.sourcePremultiplied ? kDetailFlagSourcePremultiplied : 0u) | (plan.originalPremultiplied ? kDetailFlagOriginalPremultiplied : 0u) | (plan.premultiplyOutput ? kDetailFlagPremultiplyOutput : 0u);
    p.amount = plan.amount;
    p.lumaR = (float)plan.luma[0];
    p.lumaG = (float)plan.luma[1];
    p.lumaB = (float)plan.luma[2];
    GpuViewFields source;
    if (!gpuViewFields(io.source, &source)) {
        return eStatusFailed;
    }
    setGpuSource(source, &p);
    p.outX1 = io.output.x1;
    p.outWidth = (uint32_t)io.output.width();
    p.dstStride = (uint32_t)io.filtered.rowStrideFloats;
    p.dstChannels = (uint32_t)io.filtered.nComps;

    EdgeDetailGpuBuffers b;
    b.source = EdgeFillKit::gpuViewHasPixels(io.source) ? io.source.buffer : dummy;
    b.mask = dummy;
    b.plate = dummy;
    b.blurred = dummy;
    b.out = io.filtered.buffer;

    auto bandRowsFor = [&](uint32_t width,
                           uint32_t height,
                           uint64_t reads) {
        const uint64_t fitting = std::min<uint64_t>(ctx.batchWork() / std::max<uint64_t>((uint64_t)width * reads, 1), height);

        return std::max((uint32_t)fitting / kRowsPerWorkgroup, 1u) * kRowsPerWorkgroup;
    };

    auto recordCombineBands = [&](const EdgeDetailGpuParams& combine,
                                  const EdgeDetailGpuBuffers& buffers) -> bool {
        const uint32_t outHeight = (uint32_t)io.output.height();
        const uint32_t bandRows = bandRowsFor(combine.outWidth, outHeight, 1);
        for (uint32_t first = 0; first < outHeight; first += bandRows) {
            const uint32_t rows = std::min(bandRows, outHeight - first);
            EdgeDetailGpuParams band = combine;
            band.outY1 = io.output.y1 + (int)first;
            band.outHeight = rows;
            if (!EdgeFillKit::gpuViewFloatIndex(io.filtered, io.output.x1, band.outY1, &band.dstOffset)) {
                return false;
            }
            if (!dispatchEdgeDetail(ctx, gpu::GpuKernelId::edgedetail_combine, buffers, band, band.outWidth, rows)) {
                return false;
            }
            ctx.computeBarrier();
            if (!ctx.chargeWork((uint64_t)band.outWidth * rows)) {
                return false;
            }
        }

        return true;
    };

    if (!composites) {
        p.flags |= kDetailFlagPassThrough;

        return recordCombineBands(p, b) ? eStatusOK : eStatusFailed;
    }

    // The mask, as renderOp() reads it: a Source layer's channel, or the Mask input's alpha or
    // luminance, with more than four components an empty matte. An input with no pixels over the
    // region is not handed over, and reads 0 as on the CPU.
    GpuImageView maskView;
    if (readsMaskInput(plan.maskSource)) {
        maskView = (kEdgeDetailInputMask < (int)io.inputs.size()) ? io.inputs[kEdgeDetailInputMask] : GpuImageView();
        if (maskView.nComps > 4) {
            maskView = GpuImageView();
        }
        p.flags |= kDetailFlagMaskInput | ((plan.maskSource == EdgeDetailMaskSource::MaskLuminance) ? kDetailFlagMaskLuminance : 0u);
    } else {
        for (const GpuLayerInput& layerInput : io.layerInputs) {
            if ((layerInput.inputNb == kEdgeDetailInputSource) && (layerInput.layer == plan.maskLayer)) {
                maskView = layerInput.view;
                break;
            }
        }
        p.maskComp = (uint32_t)plan.maskChannel;
    }
    GpuViewFields mask;
    if (!gpuViewFields(maskView, &mask)) {
        return eStatusFailed;
    }
    setGpuMask(mask, &p);

    const GpuImageView original = (kEdgeDetailInputOriginal < (int)io.inputs.size()) ? io.inputs[kEdgeDetailInputOriginal] : GpuImageView();
    RectI detailDomain;
    const bool hasDetail = (mask.channels != 0) && EdgeFillKit::gpuViewHasPixels(original) && (original.nComps <= 4) && PassExec::intersectRects(grownRect(io.output, plan.radiusX, plan.radiusY), original.bounds, &detailDomain) && !PassExec::isEmptyRect(detailDomain);
    if (!hasDetail) {
        return recordCombineBands(p, b) ? eStatusOK : eStatusFailed;
    }

    const uint64_t pixels = (uint64_t)detailDomain.width() * (uint64_t)detailDomain.height();
    if (pixels * (uint64_t)kColourPlanes > UINT32_MAX) {
        return eStatusFailed;
    }
    p.domX1 = detailDomain.x1;
    p.domY1 = detailDomain.y1;
    p.domWidth = (uint32_t)detailDomain.width();
    p.domHeight = (uint32_t)detailDomain.height();

    gpu::GpuBuffer* plate = nullptr;
    gpu::GpuBuffer* blurred = nullptr;
    if (!ctx.scratch((VkDeviceSize)pixels * (VkDeviceSize)kColourPlanes * sizeof(float), plate) || !plate || !ctx.scratch((VkDeviceSize)pixels * (VkDeviceSize)kColourPlanes * sizeof(float), blurred) || !blurred) {
        return eStatusFailed;
    }

    EdgeDetailGpuParams plateParams = p;
    GpuViewFields originalFields;
    if (!gpuViewFields(original, &originalFields)) {
        return eStatusFailed;
    }
    setGpuSource(originalFields, &plateParams);
    EdgeDetailGpuBuffers pb = b;
    pb.source = original.buffer;
    pb.out = plate;
    const uint32_t plateRows = bandRowsFor(plateParams.domWidth, plateParams.domHeight, 1);
    for (uint32_t first = 0; first < plateParams.domHeight; first += plateRows) {
        const uint32_t rows = std::min(plateRows, plateParams.domHeight - first);
        EdgeDetailGpuParams band = plateParams;
        band.bandFirstRow = first;
        if (!dispatchEdgeDetail(ctx, gpu::GpuKernelId::edgedetail_plate, pb, band, band.domWidth, rows)) {
            return eStatusFailed;
        }
        ctx.computeBarrier();
        if (!ctx.chargeWork((uint64_t)band.domWidth * rows)) {
            return eStatusFailed;
        }
    }

    gpu::GpuBlurImage plateImage;
    plateImage.buffer = plate;
    plateImage.bounds = PassExec::toGpuBlurRect(detailDomain);
    plateImage.strideFloats = (uint32_t)detailDomain.width() * (uint32_t)kColourPlanes;
    gpu::GpuBlurImage blurImage = plateImage;
    blurImage.buffer = blurred;
    RectI covered;
    if (!PassExec::intersectRects(io.output, detailDomain, &covered) || PassExec::isEmptyRect(covered)) {
        return recordCombineBands(p, b) ? eStatusOK : eStatusFailed;
    }
    gpu::GpuSeparableBlur blur;
    blur.src = plateImage;
    blur.srcValid = plateImage.bounds;
    blur.edgeMode = EdgeMode::Stretch;
    blur.dst = blurImage;
    blur.output = PassExec::toGpuBlurRect(covered);
    blur.domain = plateImage.bounds;
    blur.channels = (uint32_t)kColourPlanes;
    blur.weightsX = plan.weightsX;
    blur.weightsY = plan.weightsY;
    if (!gpu::recordSeparableBlur(ctx, blur)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();
    if (!ctx.chargeWork(pixels * (uint64_t)kColourPlanes * (uint64_t)(plan.weightsX.size() + plan.weightsY.size()))) {
        return eStatusFailed;
    }

    p.flags |= kDetailFlagHasDetail;
    b.mask = mask.channels ? maskView.buffer : dummy;
    b.plate = plate;
    b.blurred = blurred;

    return recordCombineBands(p, b) ? eStatusOK : eStatusFailed;
} // recordEdgeDetailGpu
#endif // NATRON_HAVE_GPU
} // anonymous namespace

void
EdgeDetailOp::createKnobs(KnobHolder* holder,
                          const KnobPagePtr& page)
{
    this->holder = holder;

    KnobDoublePtr amountKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Amount"));
    amountKnob->setName(kEdgeDetailParamAmount);
    amountKnob->setHintToolTip(EffectInstance::tr("How much of the Original's detail is added back: 1 restores it as it was, 0 leaves the Source unchanged."));
    amountKnob->setDisplayMinimum(0.);
    amountKnob->setDisplayMaximum(2.);
    amountKnob->setIncrement(0.01);
    amountKnob->setDecimals(2);
    amountKnob->setDefaultValue(1.);
    page->addKnob(amountKnob);
    amount = amountKnob;

    KnobDoublePtr sizeKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Size"));
    sizeKnob->setName(kEdgeDetailParamSize);
    sizeKnob->setValueRole(eValueRoleSize);
    sizeKnob->setHintToolTip(EffectInstance::tr("The size, in pixels, of the Gaussian the Original is blurred with: the detail is what the blur removes. A larger Size restores coarser detail. The size follows the render scale."));
    sizeKnob->setSpatial(true);
    sizeKnob->setMinimum(0.);
    sizeKnob->setDisplayMinimum(0.);
    sizeKnob->setDisplayMaximum(20.);
    sizeKnob->setIncrement(0.1);
    sizeKnob->setDecimals(1);
    sizeKnob->setDefaultValue(2.);
    page->addKnob(sizeKnob);
    size = sizeKnob;

    KnobChoicePtr maskSourceKnob = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Mask Source"));
    maskSourceKnob->setName(kEdgeDetailParamMaskSource);
    maskSourceKnob->setHintToolTip(EffectInstance::tr("Where the mask the detail is added under comes from."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kEdgeDetailMaskSourceSourceLayer, EffectInstance::tr("Source Layer").toStdString(),
                                       EffectInstance::tr("The Mask Layer channel of the Source. Without it, the Source passes through.").toStdString()));
        options.push_back(ChoiceOption(kEdgeDetailMaskSourceMaskAlpha, EffectInstance::tr("Mask Alpha").toStdString(),
                                       EffectInstance::tr("The alpha of the Mask input. Without it, the Source passes through.").toStdString()));
        options.push_back(ChoiceOption(kEdgeDetailMaskSourceMaskLuminance, EffectInstance::tr("Mask Luminance").toStdString(),
                                       EffectInstance::tr("The luminance of the Mask input. Without it, the Source passes through.").toStdString()));
        maskSourceKnob->populateChoices(options);
    }
    maskSourceKnob->setDefaultValue((int)EdgeDetailMaskSource::SourceLayer);
    page->addKnob(maskSourceKnob);
    maskSource = maskSourceKnob;

    KnobChannelSelectPtr maskLayerKnob = AppManager::createKnob<KnobChannelSelect>(holder, EffectInstance::tr("Mask Layer"));
    maskLayerKnob->setName(kEdgeDetailParamMaskLayer);
    maskLayerKnob->setAnimationEnabled(false);
    maskLayerKnob->setIsMetadataSlave(true);
    maskLayerKnob->setDefaultValue(maskLayerKnob->encode(kEdgeDetailDefaultMaskLayer));
    maskLayerKnob->setHintToolTip(EffectInstance::tr("The channel of the Source, in any of its layers, that holds the mask with Mask Source set to Source Layer: by default the edge mask an edge extension node writes. "
                                                     "A channel the Source does not have, or None, passes the Source through."));
    page->addKnob(maskLayerKnob);
    maskLayer = maskLayerKnob;

    KnobBoolPtr sourcePremultipliedKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Source Premultiplied"));
    sourcePremultipliedKnob->setName(kEdgeFillParamSourcePremultiplied);
    sourcePremultipliedKnob->setHintToolTip(EffectInstance::tr("Check it when the Source's colour is premultiplied by its alpha; it is then unpremultiplied before the detail is added."));
    sourcePremultipliedKnob->setDefaultValue(false);
    page->addKnob(sourcePremultipliedKnob);
    sourcePremultiplied = sourcePremultipliedKnob;

    KnobBoolPtr originalPremultipliedKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Original Premultiplied"));
    originalPremultipliedKnob->setName(kEdgeDetailParamOriginalPremultiplied);
    originalPremultipliedKnob->setHintToolTip(EffectInstance::tr("Check it when the Original's colour is premultiplied by its alpha; it is then unpremultiplied before its detail is measured."));
    originalPremultipliedKnob->setDefaultValue(false);
    page->addKnob(originalPremultipliedKnob);
    originalPremultiplied = originalPremultipliedKnob;

    KnobBoolPtr premultiplyOutputKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Premultiply Output"));
    premultiplyOutputKnob->setName(kEdgeFillParamPremultiplyOutput);
    premultiplyOutputKnob->setHintToolTip(EffectInstance::tr("Multiply the output colour, straight otherwise, by the Source's alpha."));
    premultiplyOutputKnob->setDefaultValue(false);
    page->addKnob(premultiplyOutputKnob);
    premultiplyOutput = premultiplyOutputKnob;
} // EdgeDetailOp::createKnobs

EdgeDetailOp::Params
EdgeDetailOp::bake(const KnobReader& reader) const
{
    Params params;

    params.amount = reader.value(amount);
    params.size = reader.value(size);
    const int source = reader.value(maskSource);
    params.maskSource = ((source >= (int)EdgeDetailMaskSource::SourceLayer) && (source <= (int)EdgeDetailMaskSource::MaskLuminance)) ? (EdgeDetailMaskSource)source : EdgeDetailMaskSource::SourceLayer;
    params.sourcePremultiplied = reader.value(sourcePremultiplied);
    params.originalPremultiplied = reader.value(originalPremultiplied);
    params.premultiplyOutput = reader.value(premultiplyOutput);
    params.time = reader.time();
    params.view = reader.view();

    return params;
}

bool
EdgeDetailOp::isIdentity(const Params& params,
                         const PassContext& /*context*/) const
{
    const EdgeDetail* node = dynamic_cast<const EdgeDetail*>(holder);

    return node ? node->restoresNothing(params) : (params.amount == 0.);
}

PassList
EdgeDetailOp::passes(const Params& params,
                     const PassContext& context) const
{
    PassList list = detailPasses(params);
#ifdef NATRON_HAVE_GPU
    const EdgeDetail* node = dynamic_cast<const EdgeDetail*>(holder);
    const EdgeDetailGeometry g = geometry(params, context);
    if (!node || (g.radiusX > (int)gpu::kGpuBlurMaxRadius) || (g.radiusY > (int)gpu::kGpuBlurMaxRadius)) {
        return list;
    }
    std::shared_ptr<EdgeDetailGpuPlan> plan = std::make_shared<EdgeDetailGpuPlan>();
    plan->restores = !node->restoresNothing(params);
    plan->maskSource = params.maskSource;
    plan->sourcePremultiplied = params.sourcePremultiplied;
    plan->originalPremultiplied = params.originalPremultiplied;
    plan->premultiplyOutput = params.premultiplyOutput;
    plan->amount = (float)params.amount;
    EdgeFillKit::workingLuma(node->getApp(), plan->luma.data());
    if (!readsMaskInput(params.maskSource) && !node->resolveMaskLayer(params.time, params.view, &plan->maskLayer, &plan->maskChannel)) {
        plan->restores = false;
    }
    plan->radiusX = g.radiusX;
    plan->radiusY = g.radiusY;
    plan->weightsX = BlurKernels::LineFilter::firGaussianWeights(g.sigmaX);
    plan->weightsY = BlurKernels::LineFilter::firGaussianWeights(g.sigmaY);
    // The composite reads the Source's colour planes, which a query for another plane does not
    // hand over.
    list.gpuAccepts = [](const GpuQuery& query) {
        return query.plane.isColorLayer();
    };
    list.gpu = [plan](const PassGpuIO& io) {
        return recordEdgeDetailGpu(io, *plan);
    };
#else
    (void)context;
#endif

    return list;
}

std::optional<GpuWeight>
EdgeDetailOp::gpuWeight(const Params& params,
                        const PassContext& context) const
{
    const EdgeDetailGeometry g = geometry(params, context);

    return gpuSizeScaledWeight((double)std::max(g.radiusX, g.radiusY));
}

EdgeDetailGeometry
EdgeDetailOp::geometry(const Params& params,
                       const PassContext& context)
{
    EdgeDetailGeometry g;
    const OfxPointD rs = context.scale.toOfxPointD();
    const double par = context.pixelAspectRatio;
    auto bounded = [](double v) {
        return (v > 0.) ? std::min(v, kMaxSizePixels) : 0.;
    };

    g.sigmaX = bounded(rs.x * (params.size / par)) / kBlurSizePerSigma;
    g.sigmaY = bounded(rs.y * params.size) / kBlurSizePerSigma;
    g.radiusX = BlurKernels::LineFilter::firGaussianRadius(g.sigmaX);
    g.radiusY = BlurKernels::LineFilter::firGaussianRadius(g.sigmaY);

    return g;
}

EdgeDetail::EdgeDetail(NodePtr node)
    : ImageNode<EdgeDetailOp>(node)
{
}

EdgeDetail::~EdgeDetail()
{
}

void
EdgeDetail::initializeKnobs()
{
    ImageNode<EdgeDetailOp>::initializeKnobs();
    NodePtr node = getNode();
    const KnobChannelSelectPtr maskLayer = op().maskLayer.lock();
    if (node && maskLayer) {
        node->declareLayerKnob(maskLayer, kEdgeDetailInputSource, LayerKnobSpec::eRoleInputBound);
    }
}

bool
EdgeDetail::resolveMaskLayer(double time,
                             ViewIdx view,
                             ImageLayerDesc* layer,
                             int* channel) const
{
    const KnobChannelSelectPtr knob = op().maskLayer.lock();
    if (!knob || knob->isNone() || !getInput(kEdgeDetailInputSource)) {
        return false;
    }
    std::list<ImageLayerDesc> present;
    // Listing the Source's layers does not change the node.
    const_cast<EdgeDetail*>(this)->getPresentLayers(time, view, kEdgeDetailInputSource, &present);

    return knob->resolve(present, layer, channel) && (*channel >= 0);
}

bool
EdgeDetail::restoresNothing(const EdgeDetailParams& params) const
{
    if ((params.amount == 0.) || !getInput(kEdgeDetailInputOriginal)) {
        return true;
    }
    if (readsMaskInput(params.maskSource)) {
        return !getInput(kEdgeDetailInputMask);
    }
    ImageLayerDesc layer;
    int channel = -1;

    return !resolveMaskLayer(params.time, params.view, &layer, &channel);
}

void
EdgeDetail::getRegionsOfInterest(double time,
                                 const RenderScale& scale,
                                 const RectD& outputRoD,
                                 const RectD& renderWindow,
                                 ViewIdx view,
                                 RoIMap* ret)
{
    ImageNode<EdgeDetailOp>::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    const EdgeDetailParams params = op().bake(KnobReader(time, view));
    if (restoresNothing(params)) {
        return;
    }
    const PassContext context = getPassContext(time, view, scale);
    const EdgeDetailGeometry g = EdgeDetailOp::geometry(params, context);
    const RectI window = PassExec::toPixelEnclosing(renderWindow, scale, context.pixelAspectRatio);

    std::vector<std::pair<EffectInstancePtr, RectD>> reads;
    reads.push_back(std::make_pair(getInput(kEdgeDetailInputOriginal), PassExec::toCanonical(grownRect(window, g.radiusX, g.radiusY), scale, context.pixelAspectRatio)));
    if (readsMaskInput(params.maskSource)) {
        reads.push_back(std::make_pair(getInput(kEdgeDetailInputMask), renderWindow));
    }
    for (const std::pair<EffectInstancePtr, RectD>& read : reads) {
        if (!read.first) {
            continue;
        }
        RoIMap::iterator found = ret->find(read.first);
        if (found != ret->end()) {
            found->second.merge(read.second);
        } else {
            (*ret)[read.first] = read.second;
        }
    }
}

void
EdgeDetail::addInputLayersNeeded(double time,
                                 ViewIdx view,
                                 const std::list<ImageLayerDesc>& producedPlanes,
                                 EffectInstance::ComponentsNeededMap* comps)
{
    ImageNode<EdgeDetailOp>::addInputLayersNeeded(time, view, producedPlanes, comps);

    const EdgeDetailParams params = op().bake(KnobReader(time, view));
    if (readsMaskInput(params.maskSource) || restoresNothing(params)) {
        return;
    }
    ImageLayerDesc layer;
    int channel = -1;
    if (!resolveMaskLayer(time, view, &layer, &channel)) {
        return;
    }
    std::list<ImageLayerDesc>& needed = (*comps)[kEdgeDetailInputSource];
    if (std::find(needed.begin(), needed.end(), layer) == needed.end()) {
        needed.push_back(layer);
    }
}

bool
EdgeDetail::getGpuExtraInputLayers(int inputNb,
                                   const ImageLayerDesc& plane,
                                   double time,
                                   ViewIdx view,
                                   std::vector<ImageLayerDesc>* layers) const
{
    if (!ImageNode<EdgeDetailOp>::getGpuExtraInputLayers(inputNb, plane, time, view, layers)) {
        return false;
    }
    if (inputNb != kEdgeDetailInputSource) {
        return true;
    }
    const EdgeDetailParams params = op().bake(KnobReader(time, view));
    ImageLayerDesc layer;
    int channel = -1;
    if (!readsMaskInput(params.maskSource) && !restoresNothing(params) && resolveMaskLayer(time, view, &layer, &channel)) {
        layers->push_back(layer);
    }

    return true;
}

bool
EdgeDetail::readsGpuInput(int inputNb,
                          const ImageLayerDesc& /*plane*/,
                          double time,
                          ViewIdx view) const
{
    if (inputNb != kEdgeDetailInputMask) {
        return true;
    }

    return readsMaskInput(op().bake(KnobReader(time, view)).maskSource);
}

bool
EdgeDetail::opPassesInputLayer(int inputNb,
                               const ImageLayerDesc& plane,
                               double time,
                               ViewIdx view,
                               ImageLayerDesc* layer) const
{
    if (inputNb != kEdgeDetailInputMask) {
        *layer = plane;

        return true;
    }

    // Resolving only reads knobs and the input's layers.
    return const_cast<EdgeDetail*>(this)->resolveInputPlaneForRender(inputNb, time, view, layer, NULL);
}

RectI
EdgeDetail::opPassesInputRoI(int inputNb,
                             double time,
                             ViewIdx view,
                             const RectI& outputRect,
                             const RenderScale& scale) const
{
    if (inputNb != kEdgeDetailInputOriginal) {
        return outputRect;
    }
    const EdgeDetailParams params = op().bake(KnobReader(time, view));
    const EdgeDetailGeometry g = EdgeDetailOp::geometry(params, getPassContext(time, view, scale));

    return grownRect(outputRect, g.radiusX, g.radiusY);
}

StatusEnum
EdgeDetail::renderOp(const RenderActionArgs& args,
                     const StagePlan& plan)
{
    const EdgeDetailParams params = op().bake(KnobReader(args.time, args.view));
    const PassList passThrough = detailPasses(params);
    RectI domain;
    if (!passScratchRect(*this, plan, passThrough, args.roi, args.time, args.mappedScale, args.view, &domain)) {
        return eStatusFailed;
    }

    bool fourChannels = false;
    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        if (it->second && ((int)it->second->getComponentsCount() == kNPlanes) && ((int)PassExec::processedBitsForImage(it->first, kNPlanes, args.processChannels).count() == kNPlanes)) {
            fourChannels = true;
        }
    }
    RectI extent;
    const bool overlapsDomain = !PassExec::isEmptyRect(domain) && PassExec::intersectRects(args.roi, domain, &extent) && !PassExec::isEmptyRect(extent);
    if (!fourChannels || !overlapsDomain || restoresNothing(params)) {
        return runPassesCpu(*this, plan, args, passThrough);
    }

    RenderCancellation cancel(this);
    const int nThreads = appPTR->getNCPUsAvailableForEffect();
    const int width = extent.width();
    const std::size_t extentPixels = (std::size_t)width * (std::size_t)extent.height();

    // A mask with no pixels over the extent still composites, so that the premultiplication
    // options apply alike to every tile.
    std::vector<float> mask(extentPixels, 0.f);
    if (params.maskSource == EdgeDetailMaskSource::SourceLayer) {
        ImageLayerDesc layer;
        int channel = -1;
        if (resolveMaskLayer(args.time, args.view, &layer, &channel)) {
            RectI roi;
            const ImagePtr image = getImage(kEdgeDetailInputSource, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
            if (image && !PassExec::isFloatImage(image)) {
                return eStatusFailed;
            }
            if (image && (channel < (int)image->getComponentsCount())) {
                const Image::ReadAccess access(image.get());
                const RectI bounds = image->getBounds();
                const int nComps = (int)image->getComponentsCount();
                if (!EdgeFillKit::forEachRow(extent.height(), (std::size_t)width, nThreads, cancel, [&](int row) {
                        PassExec::readChannelRow(image.get(), &access, bounds, nComps, channel, extent.x1, extent.y1 + row, width, 0.f, mask.data() + (std::size_t)row * width);
                    })) {
                    return eStatusFailed;
                }
            }
        }
    } else {
        ImageLayerDesc layer;
        std::shared_ptr<const EdgeFillMatte> matte;
        if (resolveInputPlaneForRender(kEdgeDetailInputMask, args.time, args.view, &layer, NULL)) {
            RectI roi;
            const ImagePtr image = getImage(kEdgeDetailInputMask, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
            matte = EdgeFillMatte::fromImage(image, extent);
        }
        if (matte && !matte->empty()) {
            std::array<double, 3> luma;
            EdgeFillKit::workingLuma(getApp(), luma.data());
            const bool luminance = (params.maskSource == EdgeDetailMaskSource::MaskLuminance);
            if (!EdgeFillKit::forEachRow(extent.height(), (std::size_t)width, nThreads, cancel, [&](int row) {
                    float* out = mask.data() + (std::size_t)row * width;
                    for (int i = 0; i < width; ++i) {
                        out[i] = EdgeFillKit::matteValue(*matte, luminance, luma.data(), extent.x1 + i, extent.y1 + row);
                    }
                })) {
                return eStatusFailed;
            }
        }
    }

    std::shared_ptr<std::vector<float>> add = std::make_shared<std::vector<float>>(extentPixels * kColourPlanes, 0.f);
    const bool masked = std::any_of(mask.begin(), mask.end(), [](float m) { return m != 0.f; });
    const PassContext context = getPassContext(args.time, args.view, args.mappedScale);
    const EdgeDetailGeometry g = EdgeDetailOp::geometry(params, context);
    const RectI originalRoD = passInputRoDPixels(*this, kEdgeDetailInputOriginal, args.time, args.mappedScale, args.view);
    RectI detailDomain;
    if (masked && !PassExec::isEmptyRect(originalRoD) && PassExec::intersectRects(grownRect(extent, g.radiusX, g.radiusY), originalRoD, &detailDomain) && !PassExec::isEmptyRect(detailDomain)) {
        ImageLayerDesc originalLayer;
        ImagePtr original;
        if (EdgeFillKit::sourceColourLayer(*this, kEdgeDetailInputOriginal, args.time, args.view, &originalLayer)) {
            RectI roi;
            // Mapped to the clip's components, as the source is read.
            original = getImage(kEdgeDetailInputOriginal, args.time, args.mappedScale, args.view, NULL, &originalLayer, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
        }
        if (original && !PassExec::isFloatImage(original)) {
            return eStatusFailed;
        }
        if (original) {
            std::vector<float> detail;
            if (!highPass(original, detailDomain, params.originalPremultiplied, g, nThreads, cancel, &detail)) {
                return eStatusFailed;
            }
            const std::size_t detailPixels = (std::size_t)detailDomain.width() * (std::size_t)detailDomain.height();
            const float amount = (float)params.amount;
            RectI covered;
            if (PassExec::intersectRects(extent, detailDomain, &covered) && !PassExec::isEmptyRect(covered)) {
                if (!EdgeFillKit::forEachRow(covered.height(), (std::size_t)covered.width(), nThreads, cancel, [&](int row) {
                        const int y = covered.y1 + row;
                        const std::size_t at = (std::size_t)(y - extent.y1) * width + (std::size_t)(covered.x1 - extent.x1);
                        const std::size_t from = (std::size_t)(y - detailDomain.y1) * detailDomain.width() + (std::size_t)(covered.x1 - detailDomain.x1);
                        const float* m = mask.data() + at;
                        for (int p = 0; p < kColourPlanes; ++p) {
                            float* out = add->data() + (std::size_t)p * extentPixels + at;
                            const float* d = detail.data() + (std::size_t)p * detailPixels + from;
                            for (int i = 0; i < covered.width(); ++i) {
                                out[i] = amount * d[i] * m[i];
                            }
                        }
                    })) {
                    return eStatusFailed;
                }
            }
        }
    }

    return runPassesCpu(*this, plan, args, detailPasses(params, add, extent));
} // EdgeDetail::renderOp

NATRON_NAMESPACE_EXIT
