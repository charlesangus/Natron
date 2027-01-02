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

#include "Defocus.h"

#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Filter/DepthOfField.h"
#include "Engine/Nodes/Filter/TracedStagesGpu.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Optics/FilmFormats.h"
#include "Engine/PoolParallelFor.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/RenderScheduler.h"
#include "Engine/TLSHolder.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBlur.h"
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
/// clamp, with the sensor-inside hold of a manual size's Filmback Offset that the table's build cannot report.
LensTrace::LensFocusClamp
withSensorHold(const DefocusParams& params,
               LensTrace::LensFocusClamp clamp)
{
    if (!std::isnan(params.sensorHeldOffsetMm)) {
        clamp.sensorInside = true;
        clamp.filmbackOffsetMm = params.sensorHeldOffsetMm;
    }

    return clamp;
}

constexpr InputSpec kDefocusInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
    InputSpec { .label = "Kernel", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Aperture", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "FrontFilter", .role = InputRole::Aux, .optional = true },
};

constexpr NodeSpec kDefocusNodeSpec = {
    .id = PLUGINID_NATRON_DEFOCUS,
    .label = "Defocus",
    .description = "Defocus the input stream, as a lens out of focus does: every pixel spreads into a bokeh of the Size, a disc, an aperture of straight or "
                   "curved blades, or the image connected to the Kernel input.\n"
                   "\n"
                   "Highlight Gain pushes the values above the Highlight Threshold away from it before the defocus and pulls them back after it, so that bright "
                   "out-of-focus highlights bloom into the bokeh's shape while the rest of the image keeps its brightness.\n"
                   "\n"
                   "Outside the image the defocus reads as Edge Mode says, and the Mask and Mix limit the result as usual.",
    .grouping = PLUGIN_GROUP_FILTER,
    .majorVersion = PLUGIN_MAJOR_NATRON_DEFOCUS,
    .icon = NATRON_IMAGES_PATH "NativeNodes/Defocus.png",
    .inputs = kDefocusInputs,
};

constexpr ImagePipelineSpec kDefocusPipeline = {
    .stages = { Stage::MaskMix, Stage::PassThroughUnprocessed, Stage::EdgeMode },
    .layers = LayerPolicy::all(),
    .op = OpKind::Passes,
};

const double kMaxSize = 500.;
// A defensive bound on either radius, in pixels, past what the knobs reach at any aspect ratio.
const double kMaxRadius = 2048.;
const int kKernelTypeDisc = 0;
const int kKernelTypeBlades = 1;
const int kKernelTypeImage = 2;
// A Kernel image larger than this many pixels is read over its image only.
const std::size_t kMaxKernelImagePixels = (std::size_t)1 << 24;
const int kFocusSideInFront = 1;
const int kFocusMethodFilmbackOffset = 1;

double
clampedKnob(double value,
            double lo,
            double hi,
            double fallback)
{
    return std::isfinite(value) ? std::min(hi, std::max(lo, value)) : fallback;
}

/**
 * @brief What the passes of one render share: the kernel's runs, the highlight, the render
 * window and the prefix tables, (width + 1) x height doubles per plane. The first pass sizes the
 * tables for the plane job it runs in, so later passes of the job only read them; only a job with
 * more planes than any before reallocates them, and never while a pass of another job runs.
 **/
struct DefocusState {
    std::vector<BokehRun> runs;
    BokehHighlight highlight;
    RectI window;
    EdgeMode edgeMode = EdgeMode::Black;

    std::mutex mutex;
    std::unique_ptr<double[]> tables;
    std::size_t capacity = 0;

    static std::size_t tablePlaneSize(const PassScratch& scratch)
    {
        return ((std::size_t)scratch.width + 1) * (std::size_t)scratch.height;
    }

    void reserve(const PassScratch& scratch)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        const std::size_t size = tablePlaneSize(scratch) * (std::size_t)scratch.nPlanes;
        if (capacity < size) {
            tables.reset(new double[size]);
            capacity = size;
        }
    }
};

using DefocusStatePtr = std::shared_ptr<DefocusState>;

/// Slot 1, every pixel of every plane: slot 0 with its highlights boosted.
std::function<PassRowFn(const PassScratch&)>
boostWorker(const DefocusStatePtr& state)
{
    return [state](const PassScratch& scratch) -> PassRowFn {
        const BokehHighlight highlight = state->highlight;
        const PassScratch* buffers = &scratch;

        return [highlight, buffers](int line) {
            const int height = buffers->height;
            const int width = buffers->width;
            const int p = line / height;
            const std::size_t row = (std::size_t)(line % height) * width;
            const float* const src = buffers->plane(0, p) + row;
            float* const dst = buffers->plane(1, p) + row;
            if (!highlight.isActive()) {
                std::copy(src, src + width, dst);

                return;
            }
            for (int x = 0; x < width; ++x) {
                dst[x] = highlight.boost(src[x]);
            }
        };
    };
}

/// The prefix table of every row of slot 1.
std::function<PassRowFn(const PassScratch&)>
prefixWorker(const DefocusStatePtr& state)
{
    return [state](const PassScratch& scratch) -> PassRowFn {
        state->reserve(scratch);
        double* const tables = state->tables.get();
        const std::size_t planeSize = DefocusState::tablePlaneSize(scratch);
        const PassScratch* buffers = &scratch;

        return [tables, planeSize, buffers](int line) {
            const int height = buffers->height;
            const int width = buffers->width;
            const int p = line / height;
            const int y = line % height;
            bokehPrefixRow(buffers->plane(1, p) + (std::size_t)y * width, width, tables + (std::size_t)p * planeSize + (std::size_t)y * (width + 1));
        };
    };
}

/// Slot 1 over the render window: the gather of the boosted source. Elsewhere slot 1 keeps the
/// boosted source, which nothing reads.
std::function<PassRowFn(const PassScratch&)>
gatherWorker(const DefocusStatePtr& state)
{
    return [state](const PassScratch& scratch) -> PassRowFn {
        state->reserve(scratch);
        const DefocusState* s = state.get();
        const double* const tables = s->tables.get();
        const std::size_t planeSize = DefocusState::tablePlaneSize(scratch);
        const PassScratch* buffers = &scratch;
        const int x1 = std::clamp(s->window.x1 - scratch.rect.x1, 0, scratch.width);
        const int x2 = std::clamp(s->window.x2 - scratch.rect.x1, x1, scratch.width);
        const int y1 = s->window.y1 - scratch.rect.y1;
        const int y2 = s->window.y2 - scratch.rect.y1;
        std::shared_ptr<std::vector<double>> acc = std::make_shared<std::vector<double>>((std::size_t)std::max(1, x2 - x1));

        return [s, tables, planeSize, buffers, x1, x2, y1, y2, acc](int line) {
            const int height = buffers->height;
            const int width = buffers->width;
            const int p = line / height;
            const int y = line % height;
            if ((y < y1) || (y >= y2) || (x1 == x2)) {
                return;
            }
            float* const dst = buffers->plane(1, p) + (std::size_t)y * width + x1;
            bokehGatherRow(tables + (std::size_t)p * planeSize, width, height, s->runs, y, x1, x2, s->edgeMode, acc->data(), dst);
        };
    };
}

/// Slot 1, every pixel of every plane: the boost undone.
std::function<PassRowFn(const PassScratch&)>
unboostWorker(const DefocusStatePtr& state)
{
    return [state](const PassScratch& scratch) -> PassRowFn {
        const BokehHighlight highlight = state->highlight;
        const PassScratch* buffers = &scratch;

        return [highlight, buffers](int line) {
            const int height = buffers->height;
            const int width = buffers->width;
            const int p = line / height;
            float* const row = buffers->plane(1, p) + (std::size_t)(line % height) * width;
            for (int x = 0; x < width; ++x) {
                row[x] = highlight.unboost(row[x]);
            }
        };
    };
}

// The fewest pixel rows a band of cells gathers together, so that its rows keep the threads busy.
const int kMinBandRows = 32;

/**
 * @brief What the passes of a render with lens aberrations share besides DefocusState: the lens
 * and, for the band being gathered, the runs of each group's kernel per cell, which kernel gives
 * for a group and a cell.
 **/
struct DefocusLensState {
    explicit DefocusLensState(const LensAberration& lensIn)
        : lens(lensIn)
    {
    }

    DefocusStatePtr base;
    LensAberration lens;
    std::function<BokehRunCache::Runs(int, int, int, const std::function<bool()>&)> kernel;
    LensBandRuns band;
    // With a traced lens, the halo its kernels are cropped to, which the gather keeps them
    // within when it moves them: band.margin is then 1.
    int capX = 0;
    int capY = 0;
};

using DefocusLensStatePtr = std::shared_ptr<DefocusLensState>;

/// The kernels of band b, spread over the lines, replacing the band before.
std::function<PassRowFn(const PassScratch&)>
lensBuildWorker(const DefocusLensStatePtr& state,
                const LensBand& b)
{
    return [state, b](const PassScratch& scratch) -> PassRowFn {
        DefocusLensState* s = state.get();
        const int nLines = scratch.height;
        const unsigned used = s->lens.groupsOf(scratch.channelBits.data(), scratch.nPlanes);
        const std::function<bool()> cancelled = passCancelled(scratch);

        return [s, b, nLines, used, cancelled](int line) {
            std::size_t first = 0;
            std::size_t end = 0;
            spreadItems(line, nLines, s->band.size(b), &first, &end);
            for (std::size_t k = first; k < end; ++k) {
                int group = 0;
                int i = 0;
                int j = 0;
                s->band.item(b, k, &group, &i, &j);
                s->band.runs[k] = (used & (1u << group)) ? s->kernel(group, i, j, cancelled) : BokehRunCache::Runs();
                if ((s->band.margin > 0) && s->band.runs[k]) {
                    s->band.centres[k] = lensCellCentre(*s->band.runs[k], s->capX, s->capY);
                }
            }
        };
    };
}

/// Slot 1 over band b's rows of the render window: the gather of the boosted source, cell by cell.
std::function<PassRowFn(const PassScratch&)>
lensGatherWorker(const DefocusLensStatePtr& state,
                 const LensBand& b)
{
    return [state, b](const PassScratch& scratch) -> PassRowFn {
        DefocusState* base = state->base.get();
        base->reserve(scratch);
        const DefocusLensState* s = state.get();
        const double* const tables = base->tables.get();
        const std::size_t planeSize = DefocusState::tablePlaneSize(scratch);
        const PassScratch* buffers = &scratch;
        const int x1 = std::clamp(base->window.x1 - scratch.rect.x1, 0, scratch.width);
        const int x2 = std::clamp(base->window.x2 - scratch.rect.x1, x1, scratch.width);
        const int y1 = std::clamp(b.y1 - scratch.rect.y1, 0, scratch.height);
        const int y2 = std::clamp(b.y2 - scratch.rect.y1, y1, scratch.height);
        std::shared_ptr<std::vector<double>> acc = std::make_shared<std::vector<double>>((std::size_t)std::max(1, x2 - x1));
        std::shared_ptr<LensBlendScratch> blend = (s->band.margin > 0) ? std::make_shared<LensBlendScratch>((std::size_t)std::max(1, x2 - x1)) : std::shared_ptr<LensBlendScratch>();

        return [s, b, tables, planeSize, buffers, x1, x2, y1, y2, acc, blend](int line) {
            const int width = buffers->width;
            const int height = buffers->height;
            const int rows = y2 - y1;
            std::size_t first = 0;
            std::size_t end = 0;
            spreadItems(line, buffers->nPlanes * height, (std::size_t)buffers->nPlanes * rows, &first, &end);
            for (std::size_t item = first; item < end; ++item) {
                const int p = (int)(item / (std::size_t)rows);
                const int y = y1 + (int)(item % (std::size_t)rows);
                const int group = s->lens.groupOf(buffers->channelBits[p]);
                const int j = s->lens.rowOf(buffers->rect.y1 + y);
                const double* const planeTables = tables + (std::size_t)p * planeSize;
                float* const dst = buffers->plane(1, p) + (std::size_t)y * width;
                if (blend) {
                    lensBlendGatherRow(s->lens, s->band, b, group, planeTables, width, height, buffers->rect.x1, buffers->rect.y1, y, x1, x2, s->base->edgeMode, blend.get(), dst + x1);
                    continue;
                }
                s->lens.forEachSegment(buffers->rect.x1 + x1, buffers->rect.x1 + x2, [&](int xa, int xb, int i) {
                    const int a = xa - buffers->rect.x1;
                    bokehGatherRow(planeTables, width, height, s->band.at(b, group, i, j), y, a, xb - buffers->rect.x1, s->base->edgeMode, acc->data(), dst + a);
                });
            }
        };
    };
}

BokehShape
shapeOf(int kernelType)
{
    switch (kernelType) {
    case kKernelTypeBlades:
        return BokehShape::Blades;
    case kKernelTypeImage:
        return BokehShape::Image;
    default:
        return BokehShape::Disc;
    }
}

#ifdef NATRON_HAVE_GPU
// The largest halo, in pixels, the GPU records; a larger defocus stays on the CPU.
const int kGpuMaxHalo = 256;

// Mirror kBlock, kBoost and kLens in Kernels/defocus.slang.
const uint32_t kGpuBlock = 256;
const uint32_t kGpuBoost = 1;
const uint32_t kGpuLens = 2;
const uint32_t kGpuEdgeBlack = 4;
const uint32_t kGpuBlend = 8;
// The most bytes of kernel runs and cell tables the GPU uploads for a render with lens aberrations;
// more stays on the CPU, which holds a band of cells' kernels at a time.
const uint64_t kGpuMaxLensBytes = (uint64_t)256 << 20;

// Mirrors DefocusParams in Kernels/defocus.slang, which has no padding between members.
struct DefocusGpuParams {
    int32_t domX1;
    int32_t domY1;
    uint32_t domWidth;
    uint32_t domHeight;
    uint32_t channels;
    uint32_t nBlocks;
    uint32_t localOffset;
    uint32_t totalOffset;
    uint32_t runCount;
    uint32_t flags;
    float threshold;
    float gain;
    float gamma;
    float rolloff;
    int32_t srcX1;
    int32_t srcY1;
    int32_t srcX2;
    int32_t srcY2;
    uint32_t srcOffset;
    uint32_t srcStride;
    int32_t outX1;
    int32_t outY1;
    uint32_t outWidth;
    uint32_t outHeight;
    uint32_t dstOffset;
    uint32_t dstStride;
    uint32_t cellTable;
    uint32_t columnMap;
    uint32_t rowMap;
    uint32_t cellColumns;
    uint32_t cellRows;
    uint32_t channelGroups;
};
static_assert(sizeof(DefocusGpuParams) == 128);
static_assert(offsetof(DefocusGpuParams, srcX1) == 56);
static_assert(offsetof(DefocusGpuParams, outX1) == 80);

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

// Every kernel of Kernels/defocus.slang binds these, in this order.
struct DefocusGpuBuffers {
    const gpu::GpuBuffer* source = nullptr;
    const gpu::GpuBuffer* runs = nullptr;
    const gpu::GpuBuffer* work = nullptr;
    const gpu::GpuBuffer* out = nullptr;
};

bool
dispatchDefocus(gpu::GpuRecordContext& ctx,
                gpu::GpuKernelId kernel,
                const DefocusGpuBuffers& b,
                const DefocusGpuParams& p,
                uint32_t width,
                uint32_t height)
{
    if (!width || !height) {
        return true;
    }

    return (bool)ctx.dispatch(kernel, { b.source, b.runs, b.work, b.out }, p, { width, height, 1 });
}

/**
 * @brief What the gather of a render with lens aberrations reads besides the runs: the cell
 * tables of appendLensRunTable() and appendLensCellMaps() in the run buffer, or with blend those
 * of a traced lens and appendLensBlendMaps(), and each channel's group.
 **/
struct DefocusGpuLens {
    uint32_t cellTable = 0;
    uint32_t columnMap = 0;
    uint32_t rowMap = 0;
    uint32_t cellColumns = 1;
    uint32_t cellRows = 1;
    uint32_t channelGroups = 0;
    bool blend = false;
};

/**
 * @brief The passes of Defocus::passes() as the GPU records them over io.domain, the CPU's
 * scratch rect: the boosted source into the work buffer, each row's block prefixes and block
 * totals, then the gather of every output pixel, unboosted, into io.filtered. packed holds the
 * runs, four words each, and with lens the cell tables, which select each output pixel's runs.
 **/
StatusEnum
recordDefocusGpu(const PassGpuIO& io,
                 const DefocusParams& params,
                 const std::vector<uint32_t>& packed,
                 const DefocusGpuLens* lens)
{
    gpu::GpuRecordContext& ctx = io.context;
    const RectI& domain = io.domain;
    const int nComps = io.nComps;
    if (PassExec::isEmptyRect(domain) || (nComps < 1) || (nComps > 4) || !io.filtered.buffer || packed.empty() || (packed.size() > UINT32_MAX)) {
        return eStatusFailed;
    }
    const uint64_t width = (uint64_t)domain.width();
    const uint64_t height = (uint64_t)domain.height();
    const uint64_t nBlocks = (width + kGpuBlock - 1) / kGpuBlock;
    const uint64_t slotFloats = width * height * (uint64_t)nComps;
    const uint64_t localFloats = (width + 1) * height * (uint64_t)nComps;
    const uint64_t totalFloats = nBlocks * height * (uint64_t)nComps;
    const uint64_t workFloats = slotFloats + localFloats + totalFloats;
    if (workFloats > UINT32_MAX) {
        return eStatusFailed;
    }

    gpu::GpuBuffer* runBuffer = nullptr;
    gpu::GpuBuffer* work = nullptr;
    const std::size_t runBytes = packed.size() * sizeof(uint32_t);
    if (!ctx.scratch(runBytes, runBuffer) || !runBuffer || !ctx.scratch(workFloats * sizeof(float), work) || !work) {
        return eStatusFailed;
    }
    const std::span<const std::byte> bytes = std::as_bytes(std::span<const uint32_t>(packed));
    const std::size_t kChunk = 65536;
    for (std::size_t offset = 0; offset < bytes.size(); offset += kChunk) {
        if (!ctx.updateBuffer(*runBuffer, offset, bytes.subspan(offset, std::min(kChunk, bytes.size() - offset)))) {
            return eStatusFailed;
        }
    }

    DefocusGpuBuffers buffers;
    buffers.source = runBuffer;
    buffers.runs = runBuffer;
    buffers.work = work;
    buffers.out = io.filtered.buffer;

    DefocusGpuParams base {};
    base.domX1 = domain.x1;
    base.domY1 = domain.y1;
    base.domWidth = (uint32_t)width;
    base.domHeight = (uint32_t)height;
    base.channels = (uint32_t)nComps;
    base.nBlocks = (uint32_t)nBlocks;
    base.localOffset = (uint32_t)slotFloats;
    base.totalOffset = (uint32_t)(slotFloats + localFloats);
    base.runCount = (uint32_t)(packed.size() / 4);
    base.flags = params.highlight.isActive() ? kGpuBoost : 0u;
    if (lens) {
        base.flags |= kGpuLens;
        base.cellTable = lens->cellTable;
        base.columnMap = lens->columnMap;
        base.rowMap = lens->rowMap;
        base.cellColumns = lens->cellColumns;
        base.cellRows = lens->cellRows;
        base.channelGroups = lens->channelGroups;
        if (lens->blend) {
            base.flags |= kGpuBlend;
        }
    }
    if (io.edgeMode == EdgeMode::Black) {
        base.flags |= kGpuEdgeBlack;
    }
    base.threshold = params.highlight.threshold;
    base.gain = params.highlight.gain;
    base.gamma = params.highlight.gamma;
    base.rolloff = params.highlight.rolloff;
    const gpu::GpuBlurImage filtered = PassExec::toGpuBlurImage(io.filtered);
    base.outX1 = io.output.x1;
    base.outY1 = io.output.y1;
    base.outWidth = (uint32_t)std::max(0, io.output.width());
    base.outHeight = (uint32_t)std::max(0, io.output.height());
    base.dstStride = filtered.strideFloats;
    if (!PassExec::isEmptyRect(io.output) && !gpuFloatIndex(filtered, io.output.x1, io.output.y1, nComps, &base.dstOffset)) {
        return eStatusFailed;
    }

    DefocusGpuParams load = base;
    if (io.source.buffer && !PassExec::isEmptyRect(io.sourceValid)) {
        const gpu::GpuBlurImage source = PassExec::toGpuBlurImage(io.source);
        load.srcX1 = io.sourceValid.x1;
        load.srcY1 = io.sourceValid.y1;
        load.srcX2 = io.sourceValid.x2;
        load.srcY2 = io.sourceValid.y2;
        load.srcStride = source.strideFloats;
        if (!gpuFloatIndex(source, io.sourceValid.x1, io.sourceValid.y1, nComps, &load.srcOffset)) {
            return eStatusFailed;
        }
        buffers.source = io.source.buffer;
    }
    if (!dispatchDefocus(ctx, gpu::GpuKernelId::defocus_load, buffers, load, base.domWidth, base.domHeight)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();
    if (!dispatchDefocus(ctx, gpu::GpuKernelId::defocus_blocks, buffers, base, base.nBlocks, base.domHeight)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();
    if (!dispatchDefocus(ctx, gpu::GpuKernelId::defocus_gather, buffers, base, base.outWidth, base.outHeight)) {
        return eStatusFailed;
    }

    return eStatusOK;
} // recordDefocusGpu
#endif // NATRON_HAVE_GPU
} // anonymous namespace

struct Defocus::ShapeCache {
    std::mutex mutex;
    BokehShapeParams shape;
    double radiusX = -1.;
    double radiusY = -1.;
    std::shared_ptr<const BokehKernel> kernel;
};

Defocus::Defocus(NodePtr node)
    : StagedImageEffect(node)
    , _size()
    , _aspectRatio()
    , _kernelType()
    , _blades()
    , _rotation()
    , _roundness()
    , _kernelChannel()
    , _highlightThreshold()
    , _highlightGain()
    , _highlightGamma()
    , _highlightRolloff()
    , _bokehKnobs()
    , _shapeCache(new ShapeCache)
    , _runCache(BokehRunCache::shared())
{
}

Defocus::~Defocus()
{
    _tracedLensKnobs.releaseDiagram(this);
}

const NodeSpec*
Defocus::nodeSpec() const
{
    return staticNodeSpec<kDefocusNodeSpec>();
}

const ImagePipelineSpec&
Defocus::imagePipelineSpec() const
{
    return staticImagePipelineSpec<kDefocusPipeline, kDefocusNodeSpec>();
}

std::string
Defocus::getInputHint(int inputNb) const
{
    switch (inputNb) {
    case kDefocusInputSource:
        return tr("The image to defocus.").toStdString();
    case kDefocusInputMask:
        return tr("The mask the defocused result is mixed with the source through.").toStdString();
    case kDefocusInputKernel:
        return tr("The Kernel: with the Image kernel type, the bokeh's shape, its Kernel Channel over its region of definition.").toStdString();
    case kDefocusInputAperture:
        return tr("The Aperture: an image whose red, green and blue are the light the aperture passes, fitted into the iris by its Aperture Map Fit and turned with the Rotation.").toStdString();
    case kDefocusInputFrontFilter:
        return tr("The Front Filter: with the Image front filter shape, a filter, dirt or a matte box in front of the lens, its transmission over its region of definition.").toStdString();
    }

    return std::string();
}

void
Defocus::initializeKnobs()
{
    const KnobPagePtr page = createControlsPage();

    KnobDoublePtr sizeKnob = AppManager::createKnob<KnobDouble>(this, tr("Size"));
    sizeKnob->setName(kDefocusParamSize);
    sizeKnob->setValueRole(eValueRoleSize);
    sizeKnob->setHintToolTip(tr("Diameter of the bokeh, in pixel units (>=0). With a traced lens, the diameter of its whole kernel at the frame centre, aberrations included, scaled without changing its shape; kernels towards the corners keep their size beside it. Below one pixel the image is left unchanged."));
    sizeKnob->setSpatial(true);
    sizeKnob->setMinimum(0.);
    sizeKnob->setMaximum(kMaxSize);
    sizeKnob->setDisplayMinimum(0.);
    sizeKnob->setDisplayMaximum(100.);
    sizeKnob->setIncrement(0.1);
    sizeKnob->setDecimals(1);
    sizeKnob->setDefaultValue(10.);
    page->addKnob(sizeKnob);
    _size = sizeKnob;

    KnobDoublePtr aspectKnob = AppManager::createKnob<KnobDouble>(this, tr("Aspect Ratio"));
    aspectKnob->setName(kDefocusParamAspectRatio);
    aspectKnob->setHintToolTip(tr("Width of the bokeh over its height: the width is the Size times the aspect ratio, the height the Size."));
    aspectKnob->setMinimum(0.1);
    aspectKnob->setMaximum(10.);
    aspectKnob->setDisplayMinimum(0.25);
    aspectKnob->setDisplayMaximum(4.);
    aspectKnob->setIncrement(0.01);
    aspectKnob->setDecimals(2);
    aspectKnob->setDefaultValue(1.);
    page->addKnob(aspectKnob);
    _aspectRatio = aspectKnob;

    KnobChoicePtr typeKnob = AppManager::createKnob<KnobChoice>(this, tr("Kernel Type"));
    typeKnob->setName(kDefocusParamKernelType);
    typeKnob->setHintToolTip(tr("The shape of the bokeh."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kDefocusParamKernelTypeDisc, tr("Disc").toStdString(), tr("A disc, as a round aperture gives.").toStdString()));
        options.push_back(ChoiceOption(kDefocusParamKernelTypeBlades, tr("Blades").toStdString(), tr("An aperture of Blades straight or curved blades.").toStdString()));
        options.push_back(ChoiceOption(kDefocusParamKernelTypeImage, tr("Image").toStdString(), tr("The Kernel input's Kernel Channel, stretched over the Size.").toStdString()));
        typeKnob->populateChoices(options);
    }
    typeKnob->setDefaultValue(kKernelTypeDisc);
    typeKnob->setAnimationEnabled(false);
    page->addKnob(typeKnob);
    _kernelType = typeKnob;

    KnobIntPtr bladesKnob = AppManager::createKnob<KnobInt>(this, tr("Blades"));
    bladesKnob->setName(kDefocusParamBlades);
    bladesKnob->setHintToolTip(tr("Blades kernel only: the number of blades of the aperture."));
    bladesKnob->setMinimum(3);
    bladesKnob->setMaximum(16);
    bladesKnob->setDisplayMinimum(3);
    bladesKnob->setDisplayMaximum(12);
    bladesKnob->setDefaultValue(6);
    page->addKnob(bladesKnob);
    _blades = bladesKnob;

    KnobDoublePtr rotationKnob = AppManager::createKnob<KnobDouble>(this, tr("Rotation"));
    rotationKnob->setName(kDefocusParamRotation);
    rotationKnob->setValueRole(eValueRoleRotate);
    rotationKnob->setHintToolTip(tr("Turns the iris blades and the Aperture map together, in degrees, counter-clockwise. At 0 a corner points up."));
    rotationKnob->setDisplayMinimum(-180.);
    rotationKnob->setDisplayMaximum(180.);
    rotationKnob->setDefaultValue(0.);
    page->addKnob(rotationKnob);
    _rotation = rotationKnob;

    KnobDoublePtr roundnessKnob = AppManager::createKnob<KnobDouble>(this, tr("Roundness"));
    roundnessKnob->setName(kDefocusParamRoundness);
    roundnessKnob->setHintToolTip(tr("Blades kernel only: how curved the blades are, from straight at 0 to the disc at 1."));
    roundnessKnob->setMinimum(0.);
    roundnessKnob->setMaximum(1.);
    roundnessKnob->setDisplayMinimum(0.);
    roundnessKnob->setDisplayMaximum(1.);
    roundnessKnob->setDefaultValue(0.);
    page->addKnob(roundnessKnob);
    _roundness = roundnessKnob;

    _bokehKnobs.addTextureKnobs(this, page);

    KnobChannelSelectPtr channelKnob = AppManager::createKnob<KnobChannelSelect>(this, tr("Kernel Channel"));
    channelKnob->setName(kDefocusParamKernelChannel);
    channelKnob->setAnimationEnabled(false);
    channelKnob->setDefaultValue(channelKnob->encode(std::string(kNatronColorViewRGBA) + ".A"));
    channelKnob->setHintToolTip(tr("Image kernel only: the channel of the Kernel input, in any of its layers, that holds the bokeh. A channel the input does not have, or None, reads 0."));
    page->addKnob(channelKnob);
    _kernelChannel = channelKnob;

    // The node's own blades and rotation shape the iris; bokeh has no light position or aperture
    // image.
    Optics::ApertureKnobOptions apertureOptions;
    apertureOptions.blades = false;
    apertureOptions.rotation = false;
    apertureOptions.shape = false;
    apertureOptions.parallax = false;
    apertureOptions.image = false;
    apertureOptions.iris = true;
    apertureOptions.map = true;
    apertureOptions.mapRotation = false;
    _apertureKnobs = Optics::ApertureKnobs::create(this, page, "aperture", "Aperture", apertureOptions);

    _tracedLensKnobs.create(this, page, _apertureKnobs);
    _tracedLensKnobs.setPreviewSettings([this](const KnobReader& reader) { return lensPreview(reader); });

    KnobChoicePtr sideKnob = AppManager::createKnob<KnobChoice>(this, tr("Focus Side"));
    sideKnob->setName(kDefocusParamFocusSide);
    sideKnob->setHintToolTip(tr("Traced lenses: which side of the focus the image is on. A lens's bokeh differs in front of the focus and behind it."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kDefocusParamFocusSideBehind, tr("Behind").toStdString(), tr("Farther than the focus.").toStdString()));
        options.push_back(ChoiceOption(kDefocusParamFocusSideInFront, tr("In Front").toStdString(), tr("Nearer than the focus.").toStdString()));
        sideKnob->populateChoices(options);
    }
    sideKnob->setDefaultValue(0);
    page->addKnob(sideKnob);
    _focusSide = sideKnob;

    KnobDoublePtr relativeKnob = AppManager::createKnob<KnobDouble>(this, tr("Relative Defocus"));
    relativeKnob->setName(kDefocusParamRelativeDefocus);
    relativeKnob->setHintToolTip(tr("Traced lenses: how far out of focus the image is, as its blur over that of a point at infinity. "
                                    "The Size stays the blur's size; this picks the lens's bokeh at that defocus. Behind the focus, 1 is infinitely far."));
    relativeKnob->setMinimum(0.01);
    relativeKnob->setMaximum(100.);
    relativeKnob->setDisplayMinimum(0.);
    relativeKnob->setDisplayMaximum(4.);
    relativeKnob->setDefaultValue(1.);
    page->addKnob(relativeKnob);
    _relativeDefocus = relativeKnob;

    _bokehKnobs.addLensKnobs(this, page);
    _creativeKnobs.addKnobs(this, page);
    _frontFilterKnobs.addKnobs(this, page);

    KnobDoublePtr thresholdKnob = AppManager::createKnob<KnobDouble>(this, tr("Highlight Threshold"));
    thresholdKnob->setName(kDefocusParamHighlightThreshold);
    thresholdKnob->setHintToolTip(tr("Values above the threshold are highlights, which Highlight Gain boosts before the defocus."));
    thresholdKnob->setMinimum(0.);
    thresholdKnob->setDisplayMinimum(0.);
    thresholdKnob->setDisplayMaximum(10.);
    thresholdKnob->setDefaultValue(1.);
    page->addKnob(thresholdKnob);
    _highlightThreshold = thresholdKnob;

    KnobDoublePtr gainKnob = AppManager::createKnob<KnobDouble>(this, tr("Highlight Gain"));
    gainKnob->setName(kDefocusParamHighlightGain);
    gainKnob->setHintToolTip(tr("How much the highlights' excess over the threshold is multiplied by before the defocus, and divided by after it, "
                                "so that they bloom into bright bokeh. 1 leaves them as they are."));
    gainKnob->setMinimum(1.);
    gainKnob->setMaximum(1000.);
    gainKnob->setDisplayMinimum(1.);
    gainKnob->setDisplayMaximum(20.);
    gainKnob->setDefaultValue(1.);
    page->addKnob(gainKnob);
    _highlightGain = gainKnob;

    KnobDoublePtr gammaKnob = AppManager::createKnob<KnobDouble>(this, tr("Highlight Gamma"));
    gammaKnob->setName(kDefocusParamHighlightGamma);
    gammaKnob->setHintToolTip(tr("Shapes the boost: the highlight's excess over the threshold, in units of the threshold, is raised to this power "
                                 "before Highlight Gain applies. Above 1 boosts values just over the threshold less and bright values more. "
                                 "The boost never darkens. 1 leaves the excess linear."));
    gammaKnob->setMinimum(0.1);
    gammaKnob->setMaximum(10.);
    gammaKnob->setDisplayMinimum(0.5);
    gammaKnob->setDisplayMaximum(4.);
    gammaKnob->setDefaultValue(1.);
    page->addKnob(gammaKnob);
    _highlightGamma = gammaKnob;

    KnobDoublePtr rolloffKnob = AppManager::createKnob<KnobDouble>(this, tr("Highlight Rolloff"));
    rolloffKnob->setName(kDefocusParamHighlightRolloff);
    rolloffKnob->setHintToolTip(tr("The value at which the boost has faded out. Below it the amount the boost adds is capped so that boosted values "
                                   "stay below the rolloff and keep their order, tapering smoothly to nothing as values approach it. Values at "
                                   "or above it are left as they are. 0 turns the rolloff off."));
    rolloffKnob->setMinimum(0.);
    rolloffKnob->setDisplayMinimum(0.);
    rolloffKnob->setDisplayMaximum(100.);
    rolloffKnob->setDefaultValue(0.);
    page->addKnob(rolloffKnob);
    _highlightRolloff = rolloffKnob;

    addStageKnobs(page);

    const KnobPagePtr lensPage = createKnob<KnobPage>(tr("Lens"));

    _tracedLensKnobs.createDiagram(this, lensPage, [this](double time) { return lensDiagramData(time); });

    KnobBoolPtr fromLensKnob = AppManager::createKnob<KnobBool>(this, tr("Size From Lens"));
    fromLensKnob->setName(kDefocusParamSizeFromLens);
    fromLensKnob->setHintToolTip(tr("The Size and Focus Side follow from a thin lens of this page's Focal Length, F Stop and Film Back Width, "
                                    "focused at the Focus Distance, imaging an object at the Object Distance. "
                                    "A traced lens always takes its focal length, f-number, film back and focus from this page."));
    fromLensKnob->setDefaultValue(false);
    fromLensKnob->setAnimationEnabled(false);
    lensPage->addKnob(fromLensKnob);
    _sizeFromLens = fromLensKnob;

    KnobDoublePtr sizeScaleKnob = AppManager::createKnob<KnobDouble>(this, tr("Size Scale"));
    sizeScaleKnob->setName(kDefocusParamSizeScale);
    sizeScaleKnob->setHintToolTip(tr("With Size From Lens: multiplies the circle of confusion the lens gives, leaving the bokeh's shape unchanged."));
    sizeScaleKnob->setMinimum(0.);
    sizeScaleKnob->setMaximum(10.);
    sizeScaleKnob->setDisplayMinimum(0.);
    sizeScaleKnob->setDisplayMaximum(10.);
    sizeScaleKnob->setDefaultValue(1.);
    lensPage->addKnob(sizeScaleKnob);
    _sizeScale = sizeScaleKnob;

    KnobDoublePtr focalLengthKnob = AppManager::createKnob<KnobDouble>(this, tr("Focal Length"));
    focalLengthKnob->setName(kDefocusParamFocalLength);
    focalLengthKnob->setHintToolTip(tr("The lens's focal length in millimetres."));
    focalLengthKnob->setMinimum(1.);
    focalLengthKnob->setMaximum(5000.);
    focalLengthKnob->setDisplayMinimum(8.);
    focalLengthKnob->setDisplayMaximum(300.);
    focalLengthKnob->setDefaultValue(50.);
    lensPage->addKnob(focalLengthKnob);
    _focalLength = focalLengthKnob;

    KnobDoublePtr fStopKnob = AppManager::createKnob<KnobDouble>(this, tr("F Stop"));
    fStopKnob->setName(kDefocusParamFStop);
    fStopKnob->setHintToolTip(tr("The aperture's f-number. Doubling it halves the bokeh."));
    fStopKnob->setMinimum(0.5);
    fStopKnob->setMaximum(128.);
    fStopKnob->setDisplayMinimum(1.);
    fStopKnob->setDisplayMaximum(32.);
    fStopKnob->setDefaultValue(2.8);
    lensPage->addKnob(fStopKnob);
    _fStop = fStopKnob;

    KnobChoicePtr filmFormatKnob = AppManager::createKnob<KnobChoice>(this, tr("Film Format"));
    filmFormatKnob->setName(kDefocusParamFilmFormat);
    filmFormatKnob->setHintToolTip(tr("The film or sensor format. It sets the Film Back Width; Custom leaves the width to you."));
    {
        std::vector<ChoiceOption> options;
        for (const Optics::FilmFormat& format : Optics::filmFormats()) {
            options.push_back(ChoiceOption(format.id, format.label, format.source));
        }
        filmFormatKnob->populateChoices(options);
    }
    filmFormatKnob->setDefaultValue(Optics::defaultFilmFormatIndex());
    filmFormatKnob->setAnimationEnabled(false);
    lensPage->addKnob(filmFormatKnob);
    _filmFormat = filmFormatKnob;

    KnobDoublePtr filmBackKnob = AppManager::createKnob<KnobDouble>(this, tr("Film Back Width"));
    filmBackKnob->setName(kDefocusParamFilmBackWidth);
    filmBackKnob->setHintToolTip(tr("The width, in millimetres, of the film back or sensor the image's width spans."));
    filmBackKnob->setMinimum(0.1);
    filmBackKnob->setMaximum(1000.);
    filmBackKnob->setDisplayMinimum(4.);
    filmBackKnob->setDisplayMaximum(70.);
    filmBackKnob->setDefaultValue(36.);
    lensPage->addKnob(filmBackKnob);
    _filmBackWidth = filmBackKnob;

    KnobChoicePtr focusMethodKnob = AppManager::createKnob<KnobChoice>(this, tr("Focus Method"));
    focusMethodKnob->setName(kDefocusParamFocusMethod);
    focusMethodKnob->setHintToolTip(tr("How the focus is set. Focal Plane focuses at the Focus Distance. Filmback Offset focuses by moving the sensor, "
                                       "as a lens racks its focus, and takes the focus distance from the Filmback Offset."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kDefocusParamFocusMethodFocalPlane, tr("Focal Plane").toStdString(), tr("Focus at the Focus Distance.").toStdString()));
        options.push_back(ChoiceOption(kDefocusParamFocusMethodFilmbackOffset, tr("Filmback Offset").toStdString(),
                                       tr("Focus by the sensor's travel from the infinity focus.").toStdString()));
        focusMethodKnob->populateChoices(options);
    }
    focusMethodKnob->setDefaultValue(0);
    focusMethodKnob->setAnimationEnabled(false);
    lensPage->addKnob(focusMethodKnob);
    _focusMethod = focusMethodKnob;

    KnobDoublePtr filmbackOffsetKnob = AppManager::createKnob<KnobDouble>(this, tr("Filmback Offset"));
    filmbackOffsetKnob->setName(kDefocusParamFilmbackOffset);
    filmbackOffsetKnob->setHintToolTip(tr("With the Filmback Offset Focus Method: the sensor's travel, in millimetres, beyond the focus at infinity. "
                                          "0 focuses at infinity and a positive offset focuses closer. A negative offset racks past infinity, where nothing is in focus and "
                                          "every depth is blurred as if in front of the focus."));
    filmbackOffsetKnob->setDisplayMinimum(-5.);
    filmbackOffsetKnob->setDisplayMaximum(5.);
    filmbackOffsetKnob->setDefaultValue(0.);
    lensPage->addKnob(filmbackOffsetKnob);
    _filmbackOffset = filmbackOffsetKnob;

    KnobDoublePtr focusKnob = AppManager::createKnob<KnobDouble>(this, tr("Focus Distance"));
    focusKnob->setName(kDefocusParamFocusDistance);
    focusKnob->setHintToolTip(tr("The distance, in metres, the lens is focused at."));
    focusKnob->setMinimum(0.);
    focusKnob->setDisplayMinimum(0.1);
    focusKnob->setDisplayMaximum(100.);
    focusKnob->setDefaultValue(5.);
    lensPage->addKnob(focusKnob);
    _focusDistance = focusKnob;

    KnobDoublePtr objectKnob = AppManager::createKnob<KnobDouble>(this, tr("Object Distance"));
    objectKnob->setName(kDefocusParamObjectDistance);
    objectKnob->setHintToolTip(tr("Size From Lens only: the distance, in metres, of what the image shows. Nearer than the Focus Distance it is in front of the focus."));
    objectKnob->setMinimum(0.);
    objectKnob->setDisplayMinimum(0.1);
    objectKnob->setDisplayMaximum(100.);
    objectKnob->setDefaultValue(10.);
    lensPage->addKnob(objectKnob);
    _objectDistance = objectKnob;

    refreshLensKnobs();
    refreshSizeKnobs();
    refreshFocusMethod();

    getNode()->declareLayerKnob(channelKnob, kDefocusInputKernel, LayerKnobSpec::eRoleInputBound);
} // Defocus::initializeKnobs

Optics::LensDiagramData
Defocus::lensDiagramData(double time) const
{
    const ViewIdx view(0);
    const DefocusParams params = getParams(time, view);

    if (!params.traced.enabled) {
        return Optics::LensDiagramData();
    }

    return _tracedLensKnobs.diagramData(KnobReader(time, view), params.traced.table, params.lens.coverage);
}

DefocusParams
Defocus::getParams(double time,
                   ViewIdx view) const
{
    const KnobReader reader(time, view);
    DefocusParams params;
    const double size = reader.value(_size);
    const double aspect = reader.value(_aspectRatio);

    params.size = std::isfinite(size) ? std::min(kMaxSize, std::max(0., size)) : 0.;
    params.aspectRatio = std::isfinite(aspect) ? std::min(10., std::max(0.1, aspect)) : 1.;
    params.shape.shape = shapeOf(reader.value(_kernelType));
    params.shape.blades = std::max(3, (int)reader.value(_blades));
    params.shape.rotation = reader.value(_rotation);
    params.shape.roundness = reader.value(_roundness);
    _bokehKnobs.readTexture(reader, &params.shape);
    params.shape.aperture = _apertureKnobs.params(reader);
    params.lens = _bokehKnobs.readLens(reader);
    // The map passes each channel its own light, so each channel gets kernels of its own.
    params.apertureMap = (params.shape.shape != BokehShape::Image) && (bool)getInput(kDefocusInputAperture);
    if (params.apertureMap) {
        params.lens.perChannel = true;
        params.lens.otherGroup = true;
        params.shape.aperture.imageRotation = params.shape.rotation;
    }
    params.highlight.threshold = (float)std::max(0., reader.value(_highlightThreshold));
    params.highlight.gain = (float)std::max(1., reader.value(_highlightGain));
    params.highlight.gamma = (float)std::max(0.1, reader.value(_highlightGamma));
    params.highlight.rolloff = (float)std::max(0., reader.value(_highlightRolloff));
    if (!std::isfinite(params.highlight.threshold) || !std::isfinite(params.highlight.gain) || !std::isfinite(params.highlight.gamma) || !std::isfinite(params.highlight.rolloff)) {
        params.highlight = BokehHighlight();
    }

    const bool sizeFromLens = reader.value(_sizeFromLens);
    const bool traced = (params.shape.shape != BokehShape::Image) && _tracedLensKnobs.traced(reader);
    if (!sizeFromLens) {
        params.manualSize = true;
        params.inFront = (reader.value(_focusSide) == kFocusSideInFront);
        params.cocAtInfinity = params.size / clampedKnob(reader.value(_relativeDefocus), 0.01, 100., 1.);
    }
    const double focalLength = clampedKnob(reader.value(_focalLength), 1., 5000., 50.);
    const double filmBack = clampedKnob(reader.value(_filmBackWidth), 0.1, 1000., 36.);
    double imageWidth = 0.;
    double imageHeight = 0.;
    double pixelAspect = 1.;
    NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    if (metadata) {
        const double par = metadata->getPixelAspectRatio(-1);
        pixelAspect = (par > 0.) ? par : 1.;
        const RectI format = metadata->getOutputFormat();
        imageWidth = (double)format.width() * ((par > 0.) ? par : 1.);
        imageHeight = (double)format.height();
    }
    const FrontFilterValues frontFilter = _frontFilterKnobs.read(reader);
    const bool frontFilterConnected = (bool)getInput(kDefocusInputFrontFilter);
    const double cornerSlope = FrontFilterKnobs::thinLensCornerSlope(focalLength, filmBack, (imageWidth > 0.) ? std::hypot(1., imageHeight / imageWidth) : 1.);
    if (!sizeFromLens && !traced) {
        params.frontFilterImage = FrontFilterKnobs::apply(frontFilter, frontFilterConnected, cornerSlope, &params.shape, &params.lens, &params.traced);

        return params;
    }

    LensTrace::LensFocusReach reach;
    bool reachable = false;
    if (traced) {
        reachable = readTracedLens(reader, imageWidth, imageHeight, pixelAspect, &params.lens.coverage, &params.traced, &reach);
        if (reachable && !sizeFromLens && (reader.value(_focusMethod) == kFocusMethodFilmbackOffset)) {
            const double offset = reader.value(_filmbackOffset);
            const double held = tracedReachableOffsetMm(reach, offset);
            if (held > offset) {
                params.sensorHeldOffsetMm = held;
            }
        }
    }
    const double fStop = clampedKnob(reader.value(_fStop), 0.5, 128., 2.8);
    if (sizeFromLens) {
        const bool byOffset = (reader.value(_focusMethod) == kFocusMethodFilmbackOffset);
        const double distance = reader.value(_focusDistance);
        const double focusMetres = (!byOffset && reachable) ? tracedReachableFocusMm(reach, distance * 1000.) / 1000. : distance;
        DepthOfFieldParams lensParams = lensDepthOfFieldParams(focalLength, fStop, filmBack, focusMetres, imageWidth, kMaxSize);
        if (byOffset) {
            const double offset = reader.value(_filmbackOffset);
            lensParams.useFocusDistanceMm = true;
            lensParams.focusDistanceMm = reachable ? reach.focusDistanceForOffsetMm(tracedReachableOffsetMm(reach, offset), focalLength) : thinLensFocusDistanceMm(focalLength, offset);
        }
        lensParams.sizeScale = clampedKnob(reader.value(_sizeScale), 0., 10., 1.);
        const DepthOfField dof(lensParams);
        const double coc = dof.coc(reader.value(_objectDistance));
        params.size = std::isfinite(coc) ? std::min(kMaxSize, std::abs(coc)) : 0.;
        params.inFront = coc < 0.;
        params.cocAtInfinity = dof.uncappedCoc(0.);
    }
    if (traced) {
        const LensTrace::LensTableParams& table = params.traced.table;
        // The traced lens is the only aberration: each cell and, in colour, each channel gets its own kernels.
        const double coverage = params.lens.coverage;
        params.lens = LensAberrationParams();
        params.lens.coverage = coverage;
        params.traced.stages.coverage = coverage;
        params.lens.perCell = true;
        params.lens.perChannel = table.colour || params.apertureMap;
        params.lens.otherGroup = params.apertureMap;
        params.lens.cellSize = (table.quality == LensTrace::LensTableQuality::Draft) ? kLensCellSize : kLensFineCellSize;
    }
    params.frontFilterImage = FrontFilterKnobs::apply(frontFilter, frontFilterConnected, cornerSlope, &params.shape, &params.lens, &params.traced);

    return params;
}

bool
Defocus::readTracedLens(const KnobReader& reader,
                        double imageWidth,
                        double imageHeight,
                        double pixelAspect,
                        const double* coverage,
                        TracedLensSettings* settings,
                        LensTrace::LensFocusReach* reach) const
{
    _tracedLensKnobs.read(reader, settings, pixelAspect);
    _creativeKnobs.apply(reader, settings);
    LensTrace::LensTableParams& table = settings->table;
    const double focalLength = clampedKnob(reader.value(_focalLength), 1., 5000., 50.);
    table.focalLengthMm = focalLength;
    table.fNumber = clampedKnob(reader.value(_fStop), 0.5, 128., 2.8);
    table.fieldRadiusMm = tracedFieldRadiusMm(clampedKnob(reader.value(_filmBackWidth), 0.1, 1000., 36.), imageWidth, imageHeight);
    if (coverage) {
        table.fieldCoverage = *coverage;
    }
    const bool byOffset = (reader.value(_focusMethod) == kFocusMethodFilmbackOffset);
    const double offset = reader.value(_filmbackOffset);
    // A manual size keeps a positive radius at infinity, which only a real focus's table agrees with.
    const bool realFocus = byOffset && !reader.value(_sizeFromLens);
    if (byOffset && !realFocus) {
        table.filmbackOffsetMm = offset;
    }
    LensTrace::LensFocusReach found;
    const bool reachable = _tracedLensKnobs.focusReach(this, reader, table, &found);
    if (!byOffset) {
        table.focusDistanceMm = tracedFocusDistanceMm(reader.value(_focusDistance) * 1000.);
    } else if (!reachable) {
        table.focusDistanceMm = tracedFocusDistanceMm(thinLensFocusDistanceMm(focalLength, offset));
    } else if (realFocus && (offset > found.largestOffsetMm)) {
        // Nearer than the lens focuses, so that the build holds it and reports the hold.
        table.focusDistanceMm = 0.5 * found.closestFocusMm;
    } else {
        table.focusDistanceMm = tracedFocusDistanceMm(found.focusDistanceForOffsetMm(tracedReachableOffsetMm(found, offset), focalLength));
    }
    if (reach) {
        *reach = found;
    }

    return reachable;
}

std::shared_ptr<const Optics::LensPreviewSettings>
Defocus::lensPreview(const KnobReader& reader) const
{
    const DefocusParams params = getParams(reader.time(), reader.view());
    std::shared_ptr<TracedLensPreview> preview = std::make_shared<TracedLensPreview>();
    preview->iris = params.shape;
    preview->aspectRatio = params.aspectRatio;
    double imageWidth = 0.;
    double imageHeight = 0.;
    double pixelAspect = 1.;
    NodeMetadataConstPtr metadata = getRenderMetadata(reader.time(), reader.view());
    if (metadata) {
        const double par = metadata->getPixelAspectRatio(-1);
        pixelAspect = (par > 0.) ? par : 1.;
        const RectI format = metadata->getOutputFormat();
        imageWidth = (double)format.width() * ((par > 0.) ? par : 1.);
        imageHeight = (double)format.height();
        if ((imageWidth > 0.) && (imageHeight > 0.)) {
            const double diagonal = std::hypot(imageWidth, imageHeight);
            preview->cornerX = imageWidth / diagonal;
            preview->cornerY = imageHeight / diagonal;
        }
    }
    // The node reads its traced lens only under a traced Lens Model; the browser previews one under any.
    readTracedLens(reader, imageWidth, imageHeight, pixelAspect, nullptr, &preview->settings);

    return preview;
}

double
Defocus::tracedDefocus(const DefocusParams& params)
{
    return tracedRelativeDefocus(params.cocAtInfinity, params.inFront ? -params.size : params.size);
}

void
Defocus::halo(const DefocusParams& params,
              const PassContext& context,
              const LensTrace::LensTable* table,
              int* haloX,
              int* haloY)
{
    *haloX = 0;
    *haloY = 0;
    double rx = 0.;
    double ry = 0.;
    radii(params, context, params.lens.maxScale(), &rx, &ry);
    if (sharp(params, context, params.lens.maxScale())) {
        return;
    }
    if (!params.traced.enabled) {
        *haloX = BokehKernel::extent(rx);
        *haloY = BokehKernel::extent(ry);

        return;
    }
    double infX = 0.;
    double infY = 0.;
    radiiAtInfinity(params, context, &infX, &infY);
    tracedKernelCaps(table, params.traced, tracedDefocus(params), rx, ry, infX, infY, kMaxRadius, haloX, haloY);
}

void
Defocus::radii(const DefocusParams& params,
               const PassContext& context,
               double* radiusX,
               double* radiusY)
{
    radii(params, context, 1., radiusX, radiusY);
}

namespace {

void
radiiAtScale(const DefocusParams& params,
             const PassContext& context,
             double scale,
             double tracedScale,
             double* radiusX,
             double* radiusY)
{
    const OfxPointD rs = context.scale.toOfxPointD();
    const double par = (context.pixelAspectRatio > 0.) ? context.pixelAspectRatio : 1.;
    // Each channel's size clamps on its own.
    const double size = ((scale == 1.) ? params.size : std::min(kMaxSize, params.size * scale)) * tracedScale;

    *radiusX = std::min(kMaxRadius, rs.x * size * params.aspectRatio / 2. / par);
    *radiusY = std::min(kMaxRadius, rs.y * size / 2.);
}

} // anon namespace

void
Defocus::radii(const DefocusParams& params,
               const PassContext& context,
               double scale,
               double* radiusX,
               double* radiusY)
{
    radiiAtScale(params, context, scale, params.tracedScale, radiusX, radiusY);
}

bool
Defocus::sharp(const DefocusParams& params,
               const PassContext& context,
               double scale)
{
    // A manual size's kernel may draw its disc under a pixel and its aberrations over many.
    double rx = 0.;
    double ry = 0.;
    radiiAtScale(params, context, scale, 1., &rx, &ry);

    return BokehKernel::isIdentityRadius(rx, ry);
}

void
Defocus::radiiAtInfinity(const DefocusParams& params,
                         const PassContext& context,
                         double* radiusX,
                         double* radiusY)
{
    tracedRadiiAtInfinity(params.cocAtInfinity * params.tracedScale, params.aspectRatio, context, radiusX, radiusY);
}

void
Defocus::scaleToManualSize(DefocusParams* params,
                           const LensTrace::LensTable* table)
{
    if (params->manualSize && params->traced.enabled && table) {
        params->tracedScale = tracedManualSizeScale(*table, params->traced, tracedDefocus(*params));
    }
}

PassList
Defocus::passes(const DefocusParams& params,
                const PassContext& context,
                const std::shared_ptr<const BokehKernel>& kernel,
                const RectI& window,
                const LensTrace::LensTable* table)
{
    PassList list;
    list.edgeMode = context.edgeMode;
    // One gather of the source, whose reads past the scratch repeat its edge rows and columns.
    list.stretchReachX = 0;
    list.stretchReachY = 0;
    if (sharp(params, context, params.lens.maxScale())) {
        return list;
    }
    int haloX = 0;
    int haloY = 0;
    halo(params, context, table, &haloX, &haloY);

    DefocusStatePtr state;
    if (kernel) {
        state = std::make_shared<DefocusState>();
        state->runs = kernel->runs();
        state->highlight = params.highlight;
        state->window = window;
        state->edgeMode = context.edgeMode;
    }
    using Worker = std::function<PassRowFn(const PassScratch&)>;

    list.scratchSlots = 2;
    list.resultSlot = 1;

    Pass boost = Pass::point(true, state ? boostWorker(state) : Worker());
    boost.slot = 1;
    list.passes.push_back(boost);

    Pass prefix = Pass::point(true, state ? prefixWorker(state) : Worker());
    prefix.slot = 1;
    list.passes.push_back(prefix);

    Pass gather = Pass::gather(haloX, haloY, true, state ? gatherWorker(state) : Worker());
    gather.slot = 1;
    // Two table reads per run.
    gather.tapsPerSample = state ? std::max<std::size_t>(1, 2 * state->runs.size()) : (std::size_t)(2 * (2 * haloY + 1));
    list.passes.push_back(gather);

    if (params.highlight.isActive()) {
        Pass unboost = Pass::point(true, state ? unboostWorker(state) : Worker());
        unboost.slot = 1;
        list.passes.push_back(unboost);
    }

    return list;
} // Defocus::passes

PassList
Defocus::lensPasses(const DefocusParams& params,
                    const PassContext& context,
                    const LensAberration& lens,
                    const std::function<BokehRunCache::Runs(int group, int i, int j, const std::function<bool()>& cancelled)>& kernel,
                    const RectI& window,
                    const LensTrace::LensTable* table)
{
    PassList list;
    list.edgeMode = context.edgeMode;
    // One gather of the source, whose reads past the scratch repeat its edge rows and columns.
    list.stretchReachX = 0;
    list.stretchReachY = 0;
    if (sharp(params, context, params.lens.maxScale())) {
        return list;
    }
    int haloX = 0;
    int haloY = 0;
    halo(params, context, table, &haloX, &haloY);
    using Worker = std::function<PassRowFn(const PassScratch&)>;

    DefocusStatePtr base = std::make_shared<DefocusState>();
    base->highlight = params.highlight;
    base->window = window;
    base->edgeMode = context.edgeMode;
    DefocusLensStatePtr state = std::make_shared<DefocusLensState>(lens);
    state->base = base;
    state->kernel = kernel;
    state->band.cells = lens.cells(window);
    state->band.groups = lens.groupCount();
    if (table) {
        state->band.margin = 1;
        state->capX = haloX;
        state->capY = haloY;
    }

    list.scratchSlots = 2;
    list.resultSlot = 1;

    // The whole halo, once, as passes() gives it for the region actions.
    Pass extent = Pass::gather(haloX, haloY, true, Worker());
    extent.slot = 1;
    extent.tapsPerSample = (std::size_t)(2 * (2 * haloY + 1)) * (table ? 2 : 1);
    list.passes.push_back(extent);

    Pass boost = Pass::point(true, boostWorker(base));
    boost.slot = 1;
    list.passes.push_back(boost);

    Pass prefix = Pass::point(true, prefixWorker(base));
    prefix.slot = 1;
    list.passes.push_back(prefix);

    // A band of cells at a time, so that only its kernels are held.
    const std::vector<LensBand> bands = lens.bands(window, kMinBandRows);
    state->band.reserve(bands);
    for (const LensBand& b : bands) {
        Pass build = Pass::point(false, lensBuildWorker(state, b));
        build.slot = 1;
        list.passes.push_back(build);

        Pass gather = Pass::point(true, lensGatherWorker(state, b));
        gather.slot = 1;
        list.passes.push_back(gather);
    }

    if (params.highlight.isActive()) {
        Pass unboost = Pass::point(true, unboostWorker(base));
        unboost.slot = 1;
        list.passes.push_back(unboost);
    }

    return list;
} // Defocus::lensPasses

bool
Defocus::fitsGpu(const DefocusParams& params,
                 const PassList& passes,
                 const LensTrace::LensTable* table)
{
#ifdef NATRON_HAVE_GPU
    if (params.traced.enabled && !table) {
        return false;
    }
    for (const Pass& pass : passes.passes) {
        if ((pass.haloX > kGpuMaxHalo) || (pass.haloY > kGpuMaxHalo)) {
            return false;
        }
    }

    return true;
#else
    Q_UNUSED(params);
    Q_UNUSED(passes);
    Q_UNUSED(table);

    return false;
#endif
}

StatusEnum
Defocus::recordPassesGpu(const PassGpuIO& io,
                         const DefocusParams& params,
                         const PassContext& context,
                         const RectI& format,
                         const std::shared_ptr<BokehRunCache>& cache,
                         const std::shared_ptr<const LensTrace::LensTable>& table,
                         const DefocusKernelImage* kernelImage)
{
#ifdef NATRON_HAVE_GPU
    const bool image = (params.shape.shape == BokehShape::Image);
    if ((image && !kernelImage) || (params.traced.enabled && (!table || !cache))) {
        return eStatusFailed;
    }
    if (!params.lens.isActive()) {
        double rx = 0.;
        double ry = 0.;
        radii(params, context, &rx, &ry);
        if (BokehKernel::isIdentityRadius(rx, ry)) {
            return eStatusFailed;
        }
        const BokehKernel kernel = image ? BokehKernel::fromImage(kernelImage->values.data(), kernelImage->width, kernelImage->height, rx, ry) : BokehKernel::gatherKernel(params.shape, rx, ry);
        if (kernel.isIdentity()) {
            return eStatusFailed;
        }
        if ((kernel.haloX() > kGpuMaxHalo) || (kernel.haloY() > kGpuMaxHalo)) {
            return eStatusFailed;
        }
        const std::vector<BokehRun> runs = kernel.runs();
        std::vector<uint32_t> packed;
        packed.reserve(runs.size() * 4);
        for (const BokehRun& run : runs) {
            packed.push_back((uint32_t)run.dy);
            packed.push_back((uint32_t)run.dx0);
            packed.push_back((uint32_t)run.length);
            packed.push_back(std::bit_cast<uint32_t>(run.weight));
        }

        return recordDefocusGpu(io, params, packed, nullptr);
    }

    if (image && !cache) {
        return eStatusFailed;
    }
    // The lens aberrations: the runs of each group's kernel in each cell of the output.
    const OfxPointD rs = context.scale.toOfxPointD();
    const LensAberration lens(params.lens, format, context.pixelAspectRatio, rs.x, rs.y);
    const bool traced = params.traced.enabled;
    const int groups = lens.groupCount();
    std::vector<std::pair<double, double>> groupRadii(groups);
    for (int g = 0; g < groups; ++g) {
        radii(params, context, lens.groupScale(g), &groupRadii[g].first, &groupRadii[g].second);
        if (!traced && ((BokehKernel::extent(groupRadii[g].first) > kGpuMaxHalo) || (BokehKernel::extent(groupRadii[g].second) > kGpuMaxHalo))) {
            return eStatusFailed;
        }
    }
    // A traced lens's kernels, cut to the halo, as renderOp() builds them.
    double u = 0.;
    double infX = 0.;
    double infY = 0.;
    int capX = 0;
    int capY = 0;
    if (traced) {
        u = tracedDefocus(params);
        radiiAtInfinity(params, context, &infX, &infY);
        halo(params, context, table.get(), &capX, &capY);
        if ((capX > kGpuMaxHalo) || (capY > kGpuMaxHalo)) {
            return eStatusFailed;
        }
    }
    LensBandRuns kernels;
    kernels.cells = lens.cells(io.output);
    kernels.groups = groups;
    kernels.margin = traced ? 1 : 0;
    LensBand all;
    all.j1 = kernels.cells.j1;
    all.j2 = kernels.cells.j1 + kernels.cells.rows;
    all.y1 = io.output.y1;
    all.y2 = io.output.y2;
    const std::size_t count = kernels.size(all);
    if (count > (std::size_t)INT_MAX) {
        return eStatusFailed;
    }
    kernels.runs.assign(count, BokehRunCache::Runs());
    kernels.centres.assign(traced ? count : 0, LensCellCentre());
    int channelBits[4] = { 0, 0, 0, 0 };
    const int nChannels = std::clamp(io.nComps, 0, 4);
    for (int c = 0; c < nChannels; ++c) {
        channelBits[c] = pixelKernelChannelBit(io.nComps, c);
    }
    const unsigned used = lens.groupsOf(channelBits, nChannels);
    // The cell table and the cell maps, then the runs as they are built, so that an upload that
    // cannot fit stops the build rather than waiting for all of it.
    const uint64_t limit = std::min<uint64_t>(kGpuMaxLensBytes, io.context.maxScratchBytes());
    const uint64_t mapWords = traced ? 3 : 1;
    LensRunTally tally(((uint64_t)lensRunTableWords(kernels) * count + mapWords * ((uint64_t)io.output.width() + (uint64_t)io.output.height())) * sizeof(uint32_t), limit);
    const BokehShapeParams shape = params.shape;
    const uint64_t imageHash = image ? BokehRunCache::imageHash(kernelImage->values.data(), kernelImage->width, kernelImage->height) : 0;
    RenderCancellation cancel(io.aborted);
    const std::function<bool()> cancelled = [&cancel]() { return cancel.check(); };
    int nThreads = appPTR->getNCPUsAvailableForEffect();
    std::shared_ptr<void> threadLease;
    if (AppTLS::isRunningScheduledTask()) {
        // A region task runs with a budget of one thread, which would build every kernel in turn on it.
        threadLease = appPTR->getRenderScheduler()->leaseCpuThreads(&nThreads);
    }
    parallelForCancellable((int)count, nThreads, cancel, [&](int k) {
        if (tally.over() || cancel.check()) {
            return;
        }
        int group = 0;
        int i = 0;
        int j = 0;
        kernels.item(all, (std::size_t)k, &group, &i, &j);
        if (!(used & (1u << group))) {
            return;
        }
        const std::pair<double, double>& r = groupRadii[group];
        if (traced) {
            kernels.runs[k] = tracedKernelRuns(*table, params.traced, lens, shape, *cache, u, r.first, r.second, infX, infY, capX, capY, group, i, j, cancelled);
            if (kernels.runs[k]) {
                kernels.centres[k] = lensCellCentre(*kernels.runs[k], capX, capY);
            }
        } else if (image) {
            kernels.runs[k] = cache->imageRuns(kernelImage->values.data(), kernelImage->width, kernelImage->height, imageHash, r.first, r.second, lens.clip(i, j));
        } else {
            const BokehShapeParams clipped = lens.cellShape(shape, i, j, group);
            kernels.runs[k] = cache ? cache->runs(clipped, r.first, r.second) : std::make_shared<const std::vector<BokehRun>>(BokehKernel::gatherKernel(clipped, r.first, r.second).runs());
        }
        tally.add(0, kernels.runs[k]);
    });
    threadLease.reset();
    if (cancel.check() || tally.over()) {
        return eStatusFailed;
    }

    std::vector<uint32_t> packed;
    std::size_t cellTable = 0;
    std::size_t columnMap = 0;
    std::size_t rowMap = 0;
    appendLensRunTable(kernels, all, &packed, &cellTable);
    if (traced) {
        appendLensBlendMaps(lens, kernels.cells, io.output, &packed, &columnMap, &rowMap);
    } else {
        appendLensCellMaps(lens, kernels.cells, io.output, &packed, &columnMap, &rowMap);
    }
    const uint64_t bytes = (uint64_t)packed.size() * sizeof(uint32_t);
    if ((bytes > kGpuMaxLensBytes) || (bytes > io.context.maxScratchBytes())) {
        return eStatusFailed;
    }
    DefocusGpuLens tables;
    tables.cellTable = (uint32_t)cellTable;
    tables.columnMap = (uint32_t)columnMap;
    tables.rowMap = (uint32_t)rowMap;
    tables.cellColumns = (uint32_t)kernels.heldColumns();
    tables.cellRows = (uint32_t)kernels.heldRows(all);
    tables.blend = traced;
    for (int c = 0; c < std::min(io.nComps, 4); ++c) {
        tables.channelGroups |= (uint32_t)lens.groupOf(pixelKernelChannelBit(io.nComps, c)) << (2 * c);
    }
    tables.channelGroups |= (uint32_t)groups << 8;

    return recordDefocusGpu(io, params, packed, &tables);
#else
    Q_UNUSED(io);
    Q_UNUSED(params);
    Q_UNUSED(context);
    Q_UNUSED(format);
    Q_UNUSED(cache);
    Q_UNUSED(table);
    Q_UNUSED(kernelImage);

    return eStatusFailed;
#endif
} // Defocus::recordPassesGpu

std::string
Defocus::kernelNotConnectedMessage()
{
    return tr("The Kernel input is not connected: the Image kernel leaves the image unchanged.").toStdString();
}

std::string
Defocus::kernelEmptyMessage()
{
    return tr("The Kernel Channel of the Kernel input is empty or black: the Image kernel leaves the image unchanged.").toStdString();
}

std::string
Defocus::apertureBlocksAllMessage()
{
    return tr("The aperture blocks all light: the image is passed through.").toStdString();
}

std::string
Defocus::frontFilterBlocksAllMessage()
{
    return tr("The front filter blocks all light: the image is passed through.").toStdString();
}

bool
Defocus::isImageKernel(double time,
                       ViewIdx view) const
{
    const KnobReader reader(time, view);

    return shapeOf(reader.value(_kernelType)) == BokehShape::Image;
}

bool
Defocus::resolveKernelChannel(double time,
                              ViewIdx view,
                              ImageLayerDesc* layer,
                              int* channel) const
{
    KnobChannelSelectPtr knob = _kernelChannel.lock();
    if (!knob || knob->isNone() || !getInput(kDefocusInputKernel)) {
        return false;
    }
    std::list<ImageLayerDesc> present;
    const_cast<Defocus*>(this)->getPresentLayers(time, view, kDefocusInputKernel, &present);

    return knob->resolve(present, layer, channel) && (*channel >= 0);
}

TracedStageGeometry
Defocus::stageGeometry(double time,
                       ViewIdx view,
                       const PassContext& context) const
{
    NodeMetadataConstPtr metadata = getRenderMetadata(time, view);

    return TracedStageGeometry(metadata ? metadata->getOutputFormat() : RectI(), context.pixelAspectRatio, context.scale);
}

PassList
Defocus::opPasses(double time,
                  ViewIdx view,
                  const RenderScale& scale) const
{
    DefocusParams params = getParams(time, view);
    if ((params.shape.shape == BokehShape::Image) && !getInput(kDefocusInputKernel)) {
        return PassList();
    }
    const PassContext context = getPassContext(time, view, scale);
    std::shared_ptr<const LensTrace::LensTable> table;
    if (params.traced.enabled) {
        table = _tracedLensKnobs.planningTable(this, time, view, params.traced.table);
        scaleToManualSize(&params, table.get());
    }
    PassList list = passes(params, context, std::shared_ptr<const BokehKernel>(), RectI(), table.get());
    const bool defocuses = !list.empty();
    const bool fits = fitsGpu(params, list, table.get());
    // Without a table, the stages' pass plans for the most they move the image.
    const std::shared_ptr<const LensTrace::LensStages> stages = table ? tracedStages(*table, params.traced) : std::shared_ptr<const LensTrace::LensStages>();
    const TracedStageGeometry geometry = stageGeometry(time, view, context);
    appendTracedStagePass(&list, params.traced, stages, geometry, RectI());

#ifdef NATRON_HAVE_GPU
    if (!list.empty() && (fits || !defocuses)) {
        RectI format;
        if (params.lens.isActive()) {
            NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
            format = metadata ? metadata->getOutputFormat() : RectI();
        }
        const std::shared_ptr<BokehRunCache> cache = _runCache;
        if (!readsSideInputs(params, (bool)getInput(kDefocusInputKernel))) {
            PassGpuRecorder defocus;
            if (defocuses) {
                defocus = [params, context, format, cache, table](const PassGpuIO& io) -> StatusEnum {
                    return recordPassesGpu(io, params, context, format, cache, table);
                };
            }
            const TracedLensSettings traced = params.traced;
            list.gpu = [traced, stages, geometry, defocus](const PassGpuIO& io) -> StatusEnum {
                return recordWithTracedStagesGpu(io, traced, stages, geometry, defocus);
            };
        } else {
            // The side inputs come from the probe, never from getImage(), which a recording must not call.
            list.gpu = [params, context, format, cache, geometry, defocuses](const PassGpuIO& io) -> StatusEnum {
                const std::shared_ptr<const DefocusSideInputs> inputs = std::static_pointer_cast<const DefocusSideInputs>(io.continuationState);
                if (!inputs || inputs->cancelled || inputs->noneNeeded || inputs->passThrough) {
                    return eStatusFailed;
                }
                DefocusParams read = params;
                applySideInputs(*inputs, read.frontFilterImage, &read.shape, &read.traced);
                const std::shared_ptr<const LensTrace::LensTable> table = inputs->table;
                if ((read.traced.enabled && !table) || ((read.shape.shape == BokehShape::Image) && !inputs->kernelImage)) {
                    return eStatusFailed;
                }
                scaleToManualSize(&read, table.get());
                const std::shared_ptr<const LensTrace::LensStages>& stages = inputs->stages;
                PassGpuRecorder defocus;
                if (defocuses) {
                    defocus = [read, context, format, cache, table, inputs](const PassGpuIO& stageIo) -> StatusEnum {
                        return recordPassesGpu(stageIo, read, context, format, cache, table, inputs->kernelImage.get());
                    };
                }

                return recordWithTracedStagesGpu(io, read.traced, stages, geometry, defocus);
            };
        }
    }
#else
    Q_UNUSED(defocuses);
    Q_UNUSED(fits);
#endif

    return list;
}

PassList
Defocus::opPassesAfterContinuation(double time,
                                   ViewIdx view,
                                   const RenderScale& scale,
                                   const std::shared_ptr<const void>& continuationState) const
{
    const std::shared_ptr<const DefocusSideInputs> inputs = std::static_pointer_cast<const DefocusSideInputs>(continuationState);
    if (!inputs || inputs->cancelled || inputs->noneNeeded) {
        return opPasses(time, view, scale);
    }
    if (inputs->passThrough) {
        return PassList();
    }
    DefocusParams params = getParams(time, view);
    applySideInputs(*inputs, params.frontFilterImage, &params.shape, &params.traced);
    if ((params.shape.shape != BokehShape::Image) || inputs->kernelImage) {
        return opPasses(time, view, scale);
    }
    // As renderOp(): an Image kernel with nothing to spread leaves the traced lens's stages, or nothing.
    const PassContext context = getPassContext(time, view, scale);
    const TracedStageGeometry geometry = stageGeometry(time, view, context);
    PassList list;
    list.edgeMode = context.edgeMode;
    appendTracedStagePass(&list, params.traced, inputs->stages, geometry, RectI());
    if (list.empty()) {
        return PassList();
    }
#ifdef NATRON_HAVE_GPU
    const TracedLensSettings traced = params.traced;
    const std::shared_ptr<const LensTrace::LensStages> stages = inputs->stages;
    list.gpu = [traced, stages, geometry](const PassGpuIO& io) -> StatusEnum {
        return recordWithTracedStagesGpu(io, traced, stages, geometry, PassGpuRecorder());
    };
#endif

    return list;
}

bool
Defocus::readsGpuInput(int inputNb,
                       const ImageLayerDesc& /*plane*/,
                       double /*time*/,
                       ViewIdx /*view*/) const
{
    return (inputNb != kDefocusInputKernel) && (inputNb != kDefocusInputAperture) && (inputNb != kDefocusInputFrontFilter);
}

GpuWeight
Defocus::gpuWeight(double time,
                   ViewIdx view,
                   unsigned int mipmapLevel) const
{
    const PassExtent extent = passListExtent(opPasses(time, view, RenderScale::fromMipmapLevel(mipmapLevel)));
    const int halo = std::max(extent.haloX, extent.haloY);
    if (halo <= 0) {
        return GpuWeight::filter();
    }

    // The gather visits every kernel row, so its cost follows the kernel's diameter.
    return gpuSizeScaledWeight(2. * halo);
}

bool
Defocus::getInputLayersRead(int inputNb,
                            double time,
                            ViewIdx view,
                            std::list<ImageLayerDesc>* layers)
{
    if ((inputNb != kDefocusInputKernel) || !isImageKernel(time, view)) {
        return false;
    }
    ImageLayerDesc layer;
    int channel = -1;
    if (!resolveKernelChannel(time, view, &layer, &channel)) {
        return false;
    }
    layers->push_back(layer);

    return true;
}

bool
Defocus::isOpIdentity(double time,
                      const RenderScale& scale,
                      const RectI& /*roi*/,
                      ViewIdx view)
{
    const bool identity = opPasses(time, view, scale).empty();
    refreshFocusWarning(time, view);

    return identity;
}

void
Defocus::refreshFocusWarning(double time,
                             ViewIdx view)
{
    // Outside a render the question comes from the user interface's refreshes at the timeline's
    // frame, which need not be the frame last rendered, and would post that frame's hold over it.
    if (!isRenderingTLS()) {
        return;
    }
    const DefocusParams params = getParams(time, view);
    if (!params.traced.enabled) {
        return;
    }
    LensTrace::LensFocusClamp clamp;
    if (_tracedLensKnobs.knownFocusClamp(KnobReader(time, view), params.traced.table, &clamp)) {
        _lensError.setWarning(getNode(), tracedFocusWarning(withSensorHold(params, clamp), 1000., "m"));
    }
}

std::shared_ptr<const BokehKernel>
Defocus::buildKernel(const DefocusParams& params,
                     const PassContext& context,
                     const DefocusKernelImage* image)
{
    double rx = 0.;
    double ry = 0.;
    radii(params, context, &rx, &ry);

    if (params.shape.shape == BokehShape::Image) {
        if (!image) {
            return std::make_shared<const BokehKernel>();
        }

        return std::make_shared<const BokehKernel>(BokehKernel::fromImage(image->values.data(), image->width, image->height, rx, ry));
    }
    ShapeCache& cache = *_shapeCache;
    const std::lock_guard<std::mutex> lock(cache.mutex);
    const bool hit = cache.kernel && (cache.radiusX == rx) && (cache.radiusY == ry) && (cache.shape == params.shape);
    if (!hit) {
        cache.kernel = std::make_shared<const BokehKernel>(BokehKernel::gatherKernel(params.shape, rx, ry));
        cache.shape = params.shape;
        cache.radiusX = rx;
        cache.radiusY = ry;
    }

    return cache.kernel;
} // Defocus::buildKernel

StatusEnum
Defocus::readKernelImage(double time,
                         ViewIdx view,
                         const RenderScale& scale,
                         const std::function<bool()>& cancelled,
                         std::shared_ptr<const DefocusKernelImage>* image,
                         bool* empty)
{
    image->reset();
    *empty = false;
    EffectInstancePtr input = getInput(kDefocusInputKernel);
    ImageLayerDesc layer;
    int channel = -1;
    ImagePtr read;
    if (input && resolveKernelChannel(time, view, &layer, &channel)) {
        RectI roi;
        // A selected layer is read as it is stored, not in the clip's colour layout.
        read = getImage(kDefocusInputKernel, time, scale, view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
        if (read && !PassExec::isFloatImage(read)) {
            return eStatusFailed;
        }
    }
    if (!read || (channel >= (int)read->getComponentsCount())) {
        *empty = (bool)input;

        return eStatusOK;
    }
    // The kernel is the input's region of definition, which getRegionsOfInterest() asked for.
    RectI frame = read->getBounds();
    RectD rodD;
    bool isProjectFormat = false;
    if (input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, &rodD, &isProjectFormat) == eStatusOK) {
        const double par = getRenderMetadata(time, view)->getPixelAspectRatio(kDefocusInputKernel);
        const RectI rodPixel = PassExec::toPixelEnclosing(rodD, scale, par);
        if (!PassExec::isEmptyRect(rodPixel) && ((std::size_t)rodPixel.width() * (std::size_t)rodPixel.height() <= kMaxKernelImagePixels)) {
            frame = rodPixel;
        }
    }
    if (PassExec::isEmptyRect(frame) || ((std::size_t)frame.width() * (std::size_t)frame.height() > kMaxKernelImagePixels)) {
        *empty = true;

        return eStatusOK;
    }
    std::shared_ptr<DefocusKernelImage> result = std::make_shared<DefocusKernelImage>();
    if (!readImageChannel(read, channel, frame, &result->values, cancelled)) {
        return eStatusOK;
    }
    // The test fromImage() makes: nothing positive gives the single tap.
    const bool black = std::none_of(result->values.begin(), result->values.end(), [](float v) {
        return std::isfinite(v) && (v > 0.f);
    });
    if (black) {
        *empty = true;

        return eStatusOK;
    }
    result->width = frame.width();
    result->height = frame.height();
    *image = result;

    return eStatusOK;
} // Defocus::readKernelImage

void
Defocus::applySideInputs(const DefocusSideInputs& inputs,
                         bool frontFilterImage,
                         BokehShapeParams* shape,
                         TracedLensSettings* traced)
{
    shape->mask = inputs.mask;
    if (inputs.mask) {
        for (int c = 0; c < 3; ++c) {
            traced->stages.apertureTint[c] = inputs.mask->mean[c];
        }
    }
    if (frontFilterImage) {
        FrontFilterKnobs::setImage(inputs.frontFilter, shape, traced);
    }
}

bool
Defocus::readsSideInputs(const DefocusParams& params,
                         bool kernelConnected)
{
    return params.apertureMap || params.frontFilterImage || ((params.shape.shape == BokehShape::Image) && kernelConnected);
}

StatusEnum
Defocus::readSideInputs(double time,
                        ViewIdx view,
                        const RenderScale& scale,
                        DefocusParams* params,
                        DefocusSideInputs* inputs)
{
    const std::function<bool()> cancelled = [this]() {
        return aborted();
    };
    inputs->scale = scale;
    if (params->apertureMap) {
        const StatusEnum status = readApertureMap(*this, kDefocusInputAperture, time, view, scale.toMipmapLevel(), params->shape.aperture, &_sideInputCaches.apertureMap, &inputs->mask, cancelled);
        if (status != eStatusOK) {
            return status;
        }
        if (cancelled()) {
            inputs->cancelled = true;

            return eStatusOK;
        }
        if (inputs->mask && inputs->mask->blocksAll()) {
            _lensError.set(getNode(), apertureBlocksAllMessage());
            inputs->passThrough = true;

            return eStatusOK;
        }
    }
    if (params->frontFilterImage) {
        bool blocksAll = false;
        const StatusEnum status = readFrontFilterImage(*this, kDefocusInputFrontFilter, time, view, scale.toMipmapLevel(), &_sideInputCaches.frontFilter, &inputs->frontFilter, &blocksAll, cancelled);
        if (status != eStatusOK) {
            return status;
        }
        if (cancelled()) {
            inputs->cancelled = true;

            return eStatusOK;
        }
        if (blocksAll && !params->traced.pupilPhase) {
            _lensError.set(getNode(), frontFilterBlocksAllMessage());
            inputs->passThrough = true;

            return eStatusOK;
        }
    }
    applySideInputs(*inputs, params->frontFilterImage, &params->shape, &params->traced);
    if (params->traced.enabled) {
        std::string error;
        bool traceCancelled = false;
        inputs->table = _tracedLensKnobs.table(this, time, view, params->traced.table, &error, &traceCancelled);
        if (traceCancelled) {
            inputs->cancelled = true;

            return eStatusOK;
        }
        if (!inputs->table) {
            _lensError.set(getNode(), error);
            inputs->passThrough = true;

            return eStatusOK;
        }
        _lensError.set(getNode(), tracedFocusWarning(withSensorHold(*params, inputs->table->focusClamp()), 1000., "m"), eMessageTypeWarning);
        inputs->stages = tracedStages(*inputs->table, params->traced);
    } else {
        _lensError.set(getNode(), std::string());
    }
    if (params->shape.shape == BokehShape::Image) {
        const StatusEnum status = readKernelImage(time, view, scale, cancelled, &inputs->kernelImage, &inputs->kernelEmpty);
        if (status != eStatusOK) {
            return status;
        }
        if (cancelled()) {
            inputs->cancelled = true;

            return eStatusOK;
        }
        setKernelWarning(inputs->kernelEmpty ? kernelEmptyMessage() : std::string());
    }

    return eStatusOK;
} // Defocus::readSideInputs

bool
Defocus::offersRenderContinuation() const
{
    return getInput(kDefocusInputKernel) || getInput(kDefocusInputAperture) || getInput(kDefocusInputFrontFilter);
}

bool
Defocus::supportsRenderContinuationOnGpu() const
{
    return offersRenderContinuation();
}

bool
Defocus::renderContinuationReadsInput(int inputNb) const
{
    return (inputNb == kDefocusInputKernel) || (inputNb == kDefocusInputAperture) || (inputNb == kDefocusInputFrontFilter);
}

bool
Defocus::getRenderContinuation(const RenderContinuationArgs& args,
                               RenderContinuation* continuation)
{
    DefocusParams params = getParams(args.time, args.view);
    std::shared_ptr<DefocusSideInputs> inputs = std::make_shared<DefocusSideInputs>();
    if (!readsSideInputs(params, (bool)getInput(kDefocusInputKernel))) {
        inputs->noneNeeded = true;
        continuation->state = inputs;

        return true;
    }
    if (readSideInputs(args.time, args.view, RenderScale::fromMipmapLevel(args.mipmapLevel), &params, inputs.get()) != eStatusOK) {
        // Without the state the GPU path fails, and the CPU render reports why.
        return false;
    }
    continuation->state = inputs;

    return true;
}

StatusEnum
Defocus::renderOp(const RenderActionArgs& args,
                  const StagePlan& plan)
{
    const PassList full = opPasses(args.time, args.view, args.mappedScale);

    if (full.empty()) {
        return runPassesCpu(*this, plan, args, full);
    }
    DefocusParams params = getParams(args.time, args.view);
    const PassContext context = getPassContext(args.time, args.view, args.mappedScale);
    std::shared_ptr<const DefocusSideInputs> inputs = std::static_pointer_cast<const DefocusSideInputs>(renderContinuationState(args.time, args.view));
    if (inputs && !inputs->cancelled && !inputs->noneNeeded && (inputs->scale == args.mappedScale)) {
        if (!inputs->passThrough) {
            applySideInputs(*inputs, params.frontFilterImage, &params.shape, &params.traced);
        }
    } else {
        std::shared_ptr<DefocusSideInputs> read = std::make_shared<DefocusSideInputs>();
        const StatusEnum status = readSideInputs(args.time, args.view, args.mappedScale, &params, read.get());
        if (status != eStatusOK) {
            return status;
        }
        inputs = read;
    }
    if (inputs->cancelled) {
        return eStatusOK;
    }
    if (inputs->passThrough) {
        return runPassesCpu(*this, plan, args, PassList());
    }
    const std::shared_ptr<const LensTrace::LensTable> table = inputs->table;
    scaleToManualSize(&params, table.get());
    // The traced lens's image stages resample what the defocus computes over the window and their reach.
    const TracedStageGeometry geometry = stageGeometry(args.time, args.view, context);
    const std::shared_ptr<const LensTrace::LensStages> stages = inputs->stages;
    int warpHaloX = 0;
    int warpHaloY = 0;
    if (stages && !stages->isIdentity()) {
        tracedStageHalo(params.traced, stages.get(), geometry, &warpHaloX, &warpHaloY);
    }
    const RectI window(args.roi.x1 - warpHaloX, args.roi.y1 - warpHaloY, args.roi.x2 + warpHaloX, args.roi.y2 + warpHaloY);
    const auto withStages = [&](PassList list) {
        list.edgeMode = context.edgeMode;
        appendTracedStagePass(&list, params.traced, stages, geometry, args.roi);

        return runPassesCpu(*this, plan, args, list);
    };
    const std::shared_ptr<const DefocusKernelImage> kernelImage = inputs->kernelImage;
    if ((params.shape.shape == BokehShape::Image) && !kernelImage) {
        return withStages(PassList());
    }
    if (!params.lens.isActive()) {
        // With the lens aberrations an analytic kernel is only built per group and cell.
        const std::shared_ptr<const BokehKernel> kernel = buildKernel(params, context, kernelImage.get());
        if (!kernel || kernel->isIdentity()) {
            return withStages(PassList());
        }

        return withStages(passes(params, context, kernel, window));
    }

    // The lens aberrations: a kernel per channel group and cell.
    NodeMetadataConstPtr metadata = getRenderMetadata(args.time, args.view);
    const RectI format = metadata ? metadata->getOutputFormat() : RectI();
    const OfxPointD rs = args.mappedScale.toOfxPointD();
    const LensAberration lens(params.lens, format, context.pixelAspectRatio, rs.x, rs.y);
    std::vector<std::pair<double, double>> groupRadii(lens.groupCount());
    for (int g = 0; g < lens.groupCount(); ++g) {
        radii(params, context, lens.groupScale(g), &groupRadii[g].first, &groupRadii[g].second);
    }
    std::function<BokehRunCache::Runs(int, int, int, const std::function<bool()>&)> build;
    const std::shared_ptr<BokehRunCache> cache = _runCache;
    if (table) {
        const double u = tracedDefocus(params);
        double infX = 0.;
        double infY = 0.;
        radiiAtInfinity(params, context, &infX, &infY);
        int capX = 0;
        int capY = 0;
        halo(params, context, table.get(), &capX, &capY);
        const TracedLensSettings traced = params.traced;
        const BokehShapeParams shape = params.shape;
        build = [cache, table, traced, lens, shape, groupRadii, u, infX, infY, capX, capY](int group, int i, int j, const std::function<bool()>& cancelled) -> BokehRunCache::Runs {
            return tracedKernelRuns(*table, traced, lens, shape, *cache, u, groupRadii[group].first, groupRadii[group].second, infX, infY, capX, capY, group, i, j, cancelled);
        };
    } else if (params.shape.shape == BokehShape::Image) {
        const uint64_t hash = BokehRunCache::imageHash(kernelImage->values.data(), kernelImage->width, kernelImage->height);
        build = [cache, kernelImage, hash, groupRadii, lens](int group, int i, int j, const std::function<bool()>&) -> BokehRunCache::Runs {
            const DefocusKernelImage& image = *kernelImage;

            return cache->imageRuns(image.values.data(), image.width, image.height, hash, groupRadii[group].first, groupRadii[group].second, lens.clip(i, j));
        };
    } else {
        const BokehShapeParams shape = params.shape;
        build = [cache, shape, groupRadii, lens](int group, int i, int j, const std::function<bool()>&) -> BokehRunCache::Runs {
            const BokehShapeParams clipped = lens.cellShape(shape, i, j, group);

            return cache->runs(clipped, groupRadii[group].first, groupRadii[group].second);
        };
    }

    return withStages(lensPasses(params, context, lens, build, window, table.get()));
}

void
Defocus::getRegionsOfInterest(double time,
                              const RenderScale& scale,
                              const RectD& outputRoD,
                              const RectD& renderWindow,
                              ViewIdx view,
                              RoIMap* ret)
{
    StagedImageEffect::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    // The whole of each side input the render reads, whatever the window, and nothing of the others.
    const DefocusParams params = getParams(time, view);
    const unsigned int level = scale.toMipmapLevel();
    RectD aperture;
    RectD frontFilter;
    RectD kernel;
    if (params.apertureMap && !sideInputRegionAtLevel(*this, kDefocusInputAperture, time, view, level, &aperture)) {
        aperture = RectD();
    }
    if (params.frontFilterImage && !sideInputRegionAtLevel(*this, kDefocusInputFrontFilter, time, view, level, &frontFilter)) {
        frontFilter = RectD();
    }
    EffectInstancePtr input = getInput(kDefocusInputKernel);
    bool isProjectFormat = false;
    if (input && (params.shape.shape == BokehShape::Image)
        && (input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, &kernel, &isProjectFormat) != eStatusOK)) {
        kernel = RectD();
    }
    setSideInputRegions(*this, { { kDefocusInputAperture, aperture }, { kDefocusInputFrontFilter, frontFilter }, { kDefocusInputKernel, kernel } }, ret);
}

void
Defocus::onEffectCreated(bool /*mayCreateFileDialog*/,
                         const CreateNodeArgs& /*args*/)
{
    refreshKernelWarning();
    refreshLensKnobs();
    refreshSizeKnobs();
    refreshFilmFormat();
    refreshFocusMethod();
}

void
Defocus::onKnobsLoaded()
{
    refreshLensKnobs();
    refreshSizeKnobs();
    refreshFilmFormat();
    refreshFocusMethod();
}

void
Defocus::onInputChanged(int /*inputNo*/)
{
    refreshKernelWarning();
}

void
Defocus::onCurrentFrameMetadataChanged(const NodeMetadata& metadata)
{
    StagedImageEffect::onCurrentFrameMetadataChanged(metadata);
    // The diagram's corner field follows the input's format.
    _tracedLensKnobs.requestDiagramRefresh(this);
}

bool
Defocus::knobChanged(KnobI* k,
                     ValueChangedReasonEnum reason,
                     ViewSpec /*view*/,
                     double /*time*/,
                     bool /*originatedFromMainThread*/)
{
    if (TracedLensKnobs::affectsDiagram(k, { kDefocusParamFStop, kDefocusParamFocalLength, kDefocusParamFilmFormat, kDefocusParamFilmBackWidth, kDefocusParamFocusMethod, kDefocusParamFilmbackOffset, kDefocusParamFocusDistance, kDefocusParamSizeFromLens })) {
        _tracedLensKnobs.requestDiagramRefresh(this);
        // A focus the lens reaches can render as an identity, which never reaches the side inputs
        // that take the hold's warning back; the next traced render posts it again if it still holds.
        if (reason != eValueChangedReasonTimeChanged) {
            _lensError.clearWarning(getNode());
        }
    }
    KnobChoicePtr type = _kernelType.lock();
    if (type && (k == type.get())) {
        refreshKernelWarning();
        refreshLensKnobs();

        return true;
    }
    KnobChoicePtr filmFormat = _filmFormat.lock();
    if (filmFormat && (k == filmFormat.get())) {
        const std::vector<Optics::FilmFormat>& formats = Optics::filmFormats();
        const int index = filmFormat->getValue();
        KnobDoublePtr width = _filmBackWidth.lock();

        if (width && (index > 0) && (index < (int)formats.size()) && (width->getValue() != formats[(std::size_t)index].widthMm)) {
            // Recorded into the choice's own undo step, so undoing the choice restores a custom width.
            recordKnobEdit(width);
            width->setValue(formats[(std::size_t)index].widthMm);
        }
        refreshFilmFormat();

        return true;
    }
    if (_frontFilterKnobs.knobChanged(k)) {
        refreshLensKnobs();

        return true;
    }
    if (_creativeKnobs.knobChanged(k, reason)) {
        _tracedLensKnobs.requestDiagramRefresh(this);

        return true;
    }
    if (_tracedLensKnobs.knobChanged(k)) {
        refreshLensKnobs();
        // The next render posts the error again if the lens still cannot be traced.
        _lensError.set(getNode(), std::string());

        return true;
    }
    KnobBoolPtr fromLens = _sizeFromLens.lock();
    if (fromLens && (k == fromLens.get())) {
        refreshSizeKnobs();

        return true;
    }
    KnobChoicePtr focusMethod = _focusMethod.lock();
    if (focusMethod && (k == focusMethod.get())) {
        refreshFocusMethod();

        return true;
    }

    return false;
}

void
Defocus::setKernelWarning(const std::string& message)
{
    const NodePtr node = getNode();

    if (!node) {
        return;
    }
    QString current;
    int type = 0;
    node->getPersistentMessage(&current, &type, false);
    if (!message.empty()) {
        if (current != QString::fromUtf8(message.c_str())) {
            node->setPersistentMessage(eMessageTypeWarning, message);
        }

        return;
    }
    // Only our own warnings are taken back: anything posted since has replaced them.
    if ((current == QString::fromUtf8(kernelNotConnectedMessage().c_str())) || (current == QString::fromUtf8(kernelEmptyMessage().c_str()))) {
        node->clearPersistentMessage(false);
    }
}

void
Defocus::refreshKernelWarning()
{
    KnobChoicePtr type = _kernelType.lock();
    const bool image = type && (shapeOf(type->getValue()) == BokehShape::Image);

    setKernelWarning((image && !getInput(kDefocusInputKernel)) ? kernelNotConnectedMessage() : std::string());
}

void
Defocus::refreshFilmFormat()
{
    KnobChoicePtr filmFormat = _filmFormat.lock();
    KnobDoublePtr width = _filmBackWidth.lock();

    if (filmFormat && width) {
        width->setAllDimensionsEnabled(filmFormat->getValue() == 0);
    }
}

void
Defocus::refreshLensKnobs()
{
    KnobChoicePtr type = _kernelType.lock();

    const bool traced = _tracedLensKnobs.refresh(this, type && (shapeOf(type->getValue()) == BokehShape::Image));
    _creativeKnobs.refresh(this, traced);
    _tracedLensKnobs.refreshDiagram(this, traced);
    _frontFilterKnobs.refresh(this, type && (shapeOf(type->getValue()) == BokehShape::Image), traced);
}

void
Defocus::refreshFocusMethod()
{
    KnobChoicePtr focusMethod = _focusMethod.lock();
    KnobDoublePtr focusDistance = _focusDistance.lock();
    KnobDoublePtr offset = _filmbackOffset.lock();
    const bool byOffset = focusMethod && (focusMethod->getValue() == kFocusMethodFilmbackOffset);

    if (focusDistance) {
        focusDistance->setAllDimensionsEnabled(!byOffset);
    }
    if (offset) {
        offset->setAllDimensionsEnabled(byOffset);
    }
}

void
Defocus::refreshSizeKnobs()
{
    KnobBoolPtr fromLens = _sizeFromLens.lock();
    const bool enabled = !(fromLens && fromLens->getValue());

    for (const KnobIPtr& knob : { KnobIPtr(_size.lock()), KnobIPtr(_focusSide.lock()), KnobIPtr(_relativeDefocus.lock()) }) {
        if (knob) {
            knob->setAllDimensionsEnabled(enabled);
        }
    }
    KnobDoublePtr sizeScale = _sizeScale.lock();
    if (sizeScale) {
        sizeScale->setAllDimensionsEnabled(!enabled);
    }
}

NATRON_NAMESPACE_EXIT
