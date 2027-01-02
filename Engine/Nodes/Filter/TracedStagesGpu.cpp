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

#include "TracedStagesGpu.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "Engine/Nodes/Image/PixelKernel.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBlur.h"
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

#ifdef NATRON_HAVE_GPU
namespace {

// Mirror kWarps, kVignettes, kEdgeBlackFlag, kPerAxis, kShaded and kShadingSize in Kernels/lensstages.slang.
const uint32_t kGpuWarps = 1;
const uint32_t kGpuVignettes = 2;
const uint32_t kGpuEdgeBlack = 4;
const uint32_t kGpuPerAxis = 8;
const uint32_t kGpuShaded = 16;
static_assert(LensTrace::LensStages::kShadingSize == 33);

// Mirrors LensStagesParams in Kernels/lensstages.slang, which has no padding between members.
struct LensStagesGpuParams {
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
    uint32_t channels;
    uint32_t flags;
    uint32_t channelMaps;
    uint32_t mapSize;
    float centreX;
    float centreY;
    float halfDiagonal;
    float par;
    float scaleX;
    float scaleY;
    float breathingX;
    float breathingY;
    float rhoMax;
    float spread;
    float maxDisplacement;
    float coverage;
    float desqueeze;
    float tintR;
    float tintG;
    float tintB;
};
static_assert(sizeof(LensStagesGpuParams) == 128);
static_assert(sizeof(LensStagesGpuParams) <= 128);
static_assert(offsetof(LensStagesGpuParams, centreX) == 64);

// The float index of pixel (x, y) of image, or false past the kernel's 32-bit indices.
bool
floatIndex(const gpu::GpuBlurImage& image,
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

// Appends a curve's n knots to the knot buffer; false when it has another count.
bool
appendKnots(const std::vector<double>& knots,
            std::size_t n,
            std::vector<float>* out)
{
    if (knots.size() != n) {
        return false;
    }
    for (double k : knots) {
        out->push_back((float)k);
    }

    return true;
}

} // anonymous namespace

StatusEnum
recordTracedStagesGpu(const PassGpuIO& io,
                      const LensTrace::LensStages& stages,
                      const TracedStageGeometry& geometry,
                      const GpuImageView& source,
                      const RectI& sourceValid)
{
    gpu::GpuRecordContext& ctx = io.context;
    const int nComps = io.nComps;
    if ((nComps < 1) || (nComps > 4) || !io.filtered.buffer) {
        return eStatusFailed;
    }
    if (PassExec::isEmptyRect(io.output)) {
        return eStatusOK;
    }
    const std::vector<double> illumination = stages.illuminationKnots();
    const std::size_t mapSize = illumination.size();
    if (mapSize < 2) {
        return eStatusFailed;
    }
    const std::vector<double>& shading = stages.shadingKnots();
    const bool shaded = stages.vignettes() && !shading.empty();
    std::vector<float> knots;
    knots.reserve(7 * mapSize + 2 + shading.size());
    for (int c = 0; c < 3; ++c) {
        if (!appendKnots(stages.scaleKnots(c), mapSize, &knots)) {
            return eStatusFailed;
        }
    }
    if (!appendKnots(illumination, mapSize, &knots)) {
        return eStatusFailed;
    }
    if (stages.perAxis()) {
        for (int c = 0; c < 3; ++c) {
            if (!appendKnots(stages.scaleKnotsY(c), mapSize, &knots)) {
                return eStatusFailed;
            }
        }
    }
    // The push constants are full, so the shading's two scalars head its grid in the buffer.
    if (shaded) {
        knots.push_back((float)stages.vignettingAmount());
        knots.push_back((float)stages.shadingExtent());
        for (double v : shading) {
            knots.push_back((float)v);
        }
    }
    gpu::GpuBuffer* knotBuffer = nullptr;
    const std::span<const std::byte> bytes = std::as_bytes(std::span<const float>(knots));
    if (!ctx.scratch(bytes.size(), knotBuffer) || !knotBuffer) {
        return eStatusFailed;
    }
    const std::size_t kChunk = 65536;
    for (std::size_t offset = 0; offset < bytes.size(); offset += kChunk) {
        if (!ctx.updateBuffer(*knotBuffer, offset, bytes.subspan(offset, std::min(kChunk, bytes.size() - offset)))) {
            return eStatusFailed;
        }
    }

    LensStagesGpuParams p {};
    p.outX1 = io.output.x1;
    p.outY1 = io.output.y1;
    p.outWidth = (uint32_t)io.output.width();
    p.outHeight = (uint32_t)io.output.height();
    const gpu::GpuBlurImage filtered = PassExec::toGpuBlurImage(io.filtered);
    p.dstStride = filtered.strideFloats;
    if (!floatIndex(filtered, io.output.x1, io.output.y1, nComps, &p.dstOffset)) {
        return eStatusFailed;
    }
    const gpu::GpuBuffer* sourceBuffer = knotBuffer;
    if (source.buffer && !PassExec::isEmptyRect(sourceValid)) {
        const gpu::GpuBlurImage src = PassExec::toGpuBlurImage(source);
        p.srcX1 = sourceValid.x1;
        p.srcY1 = sourceValid.y1;
        p.srcX2 = sourceValid.x2;
        p.srcY2 = sourceValid.y2;
        p.srcStride = src.strideFloats;
        if (!floatIndex(src, sourceValid.x1, sourceValid.y1, nComps, &p.srcOffset)) {
            return eStatusFailed;
        }
        sourceBuffer = source.buffer;
    }
    p.channels = (uint32_t)nComps;
    p.flags = (stages.warps() ? kGpuWarps : 0u) | (stages.vignettes() ? kGpuVignettes : 0u) | ((io.edgeMode == EdgeMode::Black) ? kGpuEdgeBlack : 0u) | (stages.perAxis() ? kGpuPerAxis : 0u) | (shaded ? kGpuShaded : 0u);
    // As the CPU pass, a channel that is no colour follows green's map and is not vignetted.
    for (int c = 0; c < nComps; ++c) {
        const int bit = pixelKernelChannelBit(nComps, c);
        const bool colour = (bit >= 0) && (bit <= 2);
        p.channelMaps |= (uint32_t)(colour ? bit : 1) << (2 * c);
        if (colour) {
            p.channelMaps |= 1u << (8 + c);
        }
    }
    p.mapSize = (uint32_t)mapSize;
    p.centreX = (float)geometry.centreX;
    p.centreY = (float)geometry.centreY;
    p.halfDiagonal = (float)geometry.halfDiagonal;
    p.par = (float)geometry.par;
    p.scaleX = (float)geometry.scaleX;
    p.scaleY = (float)geometry.scaleY;
    p.breathingX = (float)stages.breathingScaleX();
    p.breathingY = (float)stages.breathingScaleY();
    p.rhoMax = (float)stages.rhoMax();
    p.spread = (float)stages.vignettingSpread();
    p.maxDisplacement = (float)tracedStageMaxDisplacement(&stages);
    p.coverage = (float)stages.coverage();
    p.desqueeze = (float)stages.desqueeze();
    p.tintR = (float)stages.tintGain(0);
    p.tintG = (float)stages.tintGain(1);
    p.tintB = (float)stages.tintGain(2);

    return ctx.dispatch(gpu::GpuKernelId::lensstages_main, { sourceBuffer, knotBuffer, io.filtered.buffer }, p, { p.outWidth, p.outHeight, 1 }) ? eStatusOK : eStatusFailed;
} // recordTracedStagesGpu

StatusEnum
recordWithTracedStagesGpu(const PassGpuIO& io,
                          const TracedLensSettings& settings,
                          const std::shared_ptr<const LensTrace::LensStages>& stages,
                          const TracedStageGeometry& geometry,
                          const PassGpuRecorder& defocus)
{
    if (!stages || stages->isIdentity() || !tracedStagesRequested(settings)) {
        return defocus ? defocus(io) : eStatusFailed;
    }
    if (!defocus) {
        return recordTracedStagesGpu(io, *stages, geometry, io.source, io.sourceValid);
    }
    int haloX = 0;
    int haloY = 0;
    tracedStageHalo(settings, stages.get(), geometry, &haloX, &haloY);
    RectI grown(io.output.x1 - haloX, io.output.y1 - haloY, io.output.x2 + haloX, io.output.y2 + haloY);
    RectI window;
    if (!PassExec::intersectRects(grown, io.domain, &window) || PassExec::isEmptyRect(window) || (io.nComps < 1)) {
        return eStatusFailed;
    }
    GpuImageView between;
    between.bounds = window;
    between.nComps = io.nComps;
    between.rowStrideFloats = window.width() * io.nComps;
    if (!io.context.scratch((uint64_t)window.area() * io.nComps * sizeof(float), between.buffer) || !between.buffer) {
        return eStatusFailed;
    }
    PassGpuIO inner(io);
    inner.output = window;
    inner.filtered = between;
    if (defocus(inner) != eStatusOK) {
        return eStatusFailed;
    }
    io.context.computeBarrier();

    return recordTracedStagesGpu(io, *stages, geometry, between, window);
}
#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
