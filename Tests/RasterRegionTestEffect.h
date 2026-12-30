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

#ifndef Tests_RasterRegionTestEffect_h
#define Tests_RasterRegionTestEffect_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "MultiTimeTestEffect.h"

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/ImagePipelineSpec.h"
#include "Engine/Nodes/Image/NativeGenerator.h"
#include "Engine/Nodes/Image/Op.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuRaster.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Gpu/GpuTexture.h"
#include "Engine/GpuContext.h"
#endif

#define kTestPluginIDRasterRegion "test.natron.built-in.RasterRegion"
#define kTestPluginIDRasterRectsGenerator "test.natron.built-in.RasterRectsGenerator"
#define kTestPluginIDRasterAuxPoint "test.natron.built-in.RasterAuxPoint"

NATRON_NAMESPACE_ENTER

namespace RasterRegionTest {

inline constexpr InputSpec kSourceInputs[] = {
    InputSpec { .label = "Source" },
};

inline constexpr NodeSpec kRasterRegionSpec = {
    .id = kTestPluginIDRasterRegion,
    .label = "Test Raster Region",
    .grouping = "Other/Test",
    .inputs = kSourceInputs,
};

inline constexpr ImagePipelineSpec kCustomPipeline = {
    .stages = {},
    .layers = LayerPolicy::none(),
    .op = OpKind::Custom,
};

struct PixelRect {
    int x1, y1, x2, y2;
};

// In full-scale pixels; they overlap on [30, 50) x [24, 40).
inline constexpr PixelRect kRects[2] = { { 10, 8, 50, 40 }, { 30, 24, 80, 56 } };

inline PixelRect
scaledRect(const PixelRect& rect,
           unsigned int mipmapLevel)
{
    return PixelRect { rect.x1 >> mipmapLevel, rect.y1 >> mipmapLevel, rect.x2 >> mipmapLevel, rect.y2 >> mipmapLevel };
}

#ifdef NATRON_HAVE_GPU
// The push-constant block of region_raster_test.slang.
struct RasterParams {
    float viewport[2];
    int32_t origin[2];
    int32_t sourceSize[2];
    uint32_t sourceStride;
    uint32_t sourceOffset;
    uint32_t mode;
    uint32_t pad[3];
    float colour[4];
};

static_assert(sizeof(RasterParams) == 64);

// Whether the device blends float attachments, which every node here that draws needs.
inline bool
deviceBlendsFloat()
{
    GpuContext* context = appPTR ? appPTR->getGpuContext() : nullptr;
    gpu::GpuRuntime* runtime = (context && context->isAvailable()) ? context->runtime() : nullptr;

    return runtime && runtime->device().rasterFloatBlend();
}

// One copy per row of rect, from src, whose rows are srcRowBytes apart, into dst.
inline std::vector<VkBufferCopy>
rowCopies(const RectI& rect,
          const GpuImageView& src,
          VkDeviceSize srcRowBytes,
          const GpuImageView& dst)
{
    std::vector<VkBufferCopy> rows;
    const VkDeviceSize pixelBytes = 4 * sizeof(float);
    const VkDeviceSize dstRowBytes = (VkDeviceSize)dst.rowStrideFloats * sizeof(float);
    for (int y = rect.y1; y < rect.y2; ++y) {
        VkBufferCopy row;
        row.srcOffset = src.byteOffset + (VkDeviceSize)(y - src.bounds.y1) * srcRowBytes + (VkDeviceSize)(rect.x1 - src.bounds.x1) * pixelBytes;
        row.dstOffset = dst.byteOffset + (VkDeviceSize)(y - dst.bounds.y1) * dstRowBytes + (VkDeviceSize)(rect.x1 - dst.bounds.x1) * pixelBytes;
        row.size = (VkDeviceSize)rect.width() * pixelBytes;
        rows.push_back(row);
    }

    return rows;
}

// Two triangles covering a window of width by height pixels.
inline std::array<float, 12>
fullWindowQuad(const RectI& rect)
{
    const float w = (float)rect.width();
    const float h = (float)rect.height();

    return { 0.f, 0.f, w, 0.f, w, h, 0.f, 0.f, w, h, 0.f, h };
}

// Two triangles per rectangle of kRects at mipmapLevel, relative to rect: in a strip run, one strip, outside which
// the draws are clipped.
inline std::array<float, 24>
rectTriangles(const RectI& rect,
              unsigned int mipmapLevel)
{
    std::array<float, 24> rectangles {};
    for (int i = 0; i < 2; ++i) {
        const PixelRect r = scaledRect(kRects[i], mipmapLevel);
        const float x0 = (float)(r.x1 - rect.x1);
        const float y0 = (float)(r.y1 - rect.y1);
        const float x1 = (float)(r.x2 - rect.x1);
        const float y1 = (float)(r.y2 - rect.y1);
        const std::array<float, 12> corners = { x0, y0, x1, y0, x1, y1, x0, y0, x1, y1, x0, y1 };
        std::copy(corners.begin(), corners.end(), rectangles.begin() + 12 * i);
    }

    return rectangles;
}

// Copies the last attachment args.context drew into, which covers args.outputRect, into args.output.
inline StatusEnum
copyAttachmentToOutput(const GpuRenderArgs& args,
                       const gpu::GpuTexture& attachment)
{
    const GpuImageView& output = args.output;
    const RectI& rect = args.outputRect;
    const VkDeviceSize rowBytes = (VkDeviceSize)rect.width() * 4 * sizeof(float);
    if ((output.bounds == rect) && (output.rowStrideFloats == rect.width() * 4) && ((output.byteOffset % (4 * sizeof(float))) == 0)) {
        return args.context.copyToImage(*output.buffer, output.byteOffset).ok() ? eStatusOK : eStatusFailed;
    }
    gpu::GpuBuffer* packed = nullptr;
    if (!args.context.scratch(attachment.packedBytes(), packed) || !packed || !args.context.copyToImage(*packed)) {
        return eStatusFailed;
    }
    GpuImageView packedView;
    packedView.bounds = rect;
    packedView.rowStrideFloats = rect.width() * 4;
    packedView.nComps = 4;
    const std::vector<VkBufferCopy> rows = rowCopies(rect, packedView, rowBytes, output);

    return args.context.copyBuffer(*packed, *output.buffer, rows).ok() ? eStatusOK : eStatusFailed;
}
#endif

// What prepareOpGpu() hands renderOpGpu(): the colour of the rectangles, as read back from the device.
struct PreparedColour {
    float value;
};

/**
 * @brief A Custom op over 4-component float images. With Draw Rects on, it adds Rect Value to every channel inside
 * each of kRects, so their overlap gains twice that; on the GPU it draws that, the Source with a full-window quad and
 * the rectangles with additive blending, and so records on the graphics queue. With Draw Rects off it copies its
 * Source, on the GPU without drawing.
 *
 * On the GPU the rectangles' colour is not the knob's: prepareOpGpu() fills a device buffer with Rect Value, reads it
 * back through a staging buffer and hands the value read to renderOpGpu(). It keeps what it read per value of the knob,
 * submitting only for a value it has not read yet. With Spin In Prepare on, the prepare instead waits for the frame to
 * be aborted and fails.
 *
 * With Extra Passes above zero, the GPU render first records that many raster passes into a scratch attachment that is
 * never read, each followed by chargeWork(), so a stop can land between command buffers. They change no output pixel,
 * so the CPU render does not depend on the knob.
 *
 * With Too Large Above Rows above zero, the GPU render of a rect taller than that reports the region too large for
 * the device and fails, as a node whose own work outgrows the device's scratch does.
 **/
class RasterRegionTestEffect
    : public StagedImageEffect {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new RasterRegionTestEffect(node);
    }

    explicit RasterRegionTestEffect(NodePtr node)
        : StagedImageEffect(node)
        , _prepareCalls(0)
        , _prepareSubmissions(0)
        , _prepareSpinning(false)
        , _extraPassesRecorded(0)
        , _tallestRecordedRows(0)
    {
    }

    int prepareCalls() const
    {
        return _prepareCalls.load();
    }

    // The prepares that submitted device work and read its result back.
    int prepareSubmissions() const
    {
        return _prepareSubmissions.load();
    }

    // Whether a prepare is waiting for the frame to be aborted.
    bool prepareSpinning() const
    {
        return _prepareSpinning.load();
    }

    // The extra raster passes renderOpGpu() has recorded.
    int extraPassesRecorded() const
    {
        return _extraPassesRecorded.load();
    }

    // The most rows of any rect renderOpGpu() went on to record after the Too Large Above Rows check.
    int tallestRecordedRows() const
    {
        return _tallestRecordedRows.load();
    }

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kRasterRegionSpec>();
    }

    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticImagePipelineSpec<kCustomPipeline, kRasterRegionSpec>();
    }

    virtual void addAcceptedComponents(int /*inputNb*/,
                                       std::list<ImageLayerDesc>* comps) OVERRIDE FINAL
    {
        comps->push_back(ImageLayerDesc::getRGBAComponents());
    }

private:
    virtual void initializeKnobs() OVERRIDE FINAL
    {
        const KnobPagePtr page = createControlsPage();
        KnobBoolPtr drawRects = createKnob<KnobBool>(std::string("Draw Rects"));
        drawRects->setName("drawRects");
        drawRects->setAnimationEnabled(false);
        drawRects->setDefaultValue(true);
        page->addKnob(drawRects);
        _drawRects = drawRects;
        KnobDoublePtr rectValue = createKnob<KnobDouble>(std::string("Rect Value"));
        rectValue->setName("rectValue");
        rectValue->setAnimationEnabled(false);
        rectValue->setDefaultValue(1.);
        page->addKnob(rectValue);
        _rectValue = rectValue;
        KnobBoolPtr spinInPrepare = createKnob<KnobBool>(std::string("Spin In Prepare"));
        spinInPrepare->setName("spinInPrepare");
        spinInPrepare->setAnimationEnabled(false);
        spinInPrepare->setDefaultValue(false);
        page->addKnob(spinInPrepare);
        _spinInPrepare = spinInPrepare;
        KnobIntPtr extraPasses = createKnob<KnobInt>(std::string("Extra Passes"));
        extraPasses->setName("extraPasses");
        extraPasses->setAnimationEnabled(false);
        extraPasses->setDefaultValue(0);
        page->addKnob(extraPasses);
        _extraPasses = extraPasses;
        KnobIntPtr tooLargeAboveRows = createKnob<KnobInt>(std::string("Too Large Above Rows"));
        tooLargeAboveRows->setName("tooLargeAboveRows");
        tooLargeAboveRows->setAnimationEnabled(false);
        tooLargeAboveRows->setDefaultValue(0);
        page->addKnob(tooLargeAboveRows);
        _tooLargeAboveRows = tooLargeAboveRows;
        addStageKnobs(page);
    }

    float rectValue(double time,
                    ViewIdx view) const
    {
        KnobDoublePtr knob = _rectValue.lock();

        return knob ? (float)knob->getValueAtTime(time, 0, view) : 1.f;
    }

    bool spinsInPrepare(double time,
                        ViewIdx view) const
    {
        KnobBoolPtr knob = _spinInPrepare.lock();

        return knob && knob->getValueAtTime(time, 0, view);
    }

    int extraPasses(double time,
                    ViewIdx view) const
    {
        KnobIntPtr knob = _extraPasses.lock();

        return knob ? std::max(0, (int)knob->getValueAtTime(time, 0, view)) : 0;
    }

    int tooLargeAboveRows(double time,
                          ViewIdx view) const
    {
        KnobIntPtr knob = _tooLargeAboveRows.lock();

        return knob ? std::max(0, (int)knob->getValueAtTime(time, 0, view)) : 0;
    }

    bool drawsRects(double time,
                    ViewIdx view) const
    {
        KnobBoolPtr knob = _drawRects.lock();

        return knob && knob->getValueAtTime(time, 0, view);
    }

    virtual bool isOpIdentity(double /*time*/,
                              const RenderScale& /*scale*/,
                              const RectI& /*roi*/,
                              ViewIdx /*view*/) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& /*plan*/) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        const bool draws = drawsRects(args.time, args.view);
        const float value = rectValue(args.time, args.view);
        const unsigned int mipmapLevel = args.mappedScale.toMipmapLevel();
        const PixelRect rects[2] = { scaledRect(kRects[0], mipmapLevel), scaledRect(kRects[1], mipmapLevel) };
        for (const std::pair<ImageLayerDesc, ImagePtr>& output : args.outputLayers) {
            const ImagePtr& dst = output.second;
            if (!dst || (dst->getBitDepth() != eImageBitDepthFloat) || (dst->getComponentsCount() != 4)) {
                return eStatusFailed;
            }
            const ImagePtr src = fetchInputAt(0, args.time, args, &output.first);
            if (src && (src->getBitDepth() != eImageBitDepthFloat)) {
                return eStatusFailed;
            }
            const int srcComps = src ? std::min(4, (int)src->getComponentsCount()) : 0;
            std::unique_ptr<Image::ReadAccess> srcAccess;
            if (src) {
                srcAccess.reset(new Image::ReadAccess(src->getReadRights()));
            }
            Image::WriteAccess dstAccess(dst.get());
            for (int y = args.roi.y1; y < args.roi.y2; ++y) {
                for (int x = args.roi.x1; x < args.roi.x2; ++x) {
                    float* pixel = (float*)dstAccess.pixelAt(x, y);
                    if (!pixel) {
                        return eStatusFailed;
                    }
                    const float* in = srcAccess ? (const float*)srcAccess->pixelAt(x, y) : nullptr;
                    float added = 0.f;
                    if (draws) {
                        for (const PixelRect& r : rects) {
                            if ((x >= r.x1) && (x < r.x2) && (y >= r.y1) && (y < r.y2)) {
                                added += value;
                            }
                        }
                    }
                    for (int c = 0; c < 4; ++c) {
                        pixel[c] = ((in && (c < srcComps)) ? in[c] : 0.f) + added;
                    }
                }
            }
        }

        return eStatusOK;
    }

    virtual bool canRenderOpOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
#ifdef NATRON_HAVE_GPU
        if ((query.bitDepth != eImageBitDepthFloat) || (query.nComps != 4) || query.hasMask) {
            return false;
        }
        if (!drawsRects(query.time, query.view)) {
            return true;
        }

        return deviceBlendsFloat();
#else
        Q_UNUSED(query);

        return false;
#endif
    }

    virtual bool opGpuRecordsDraws(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return drawsRects(query.time, query.view);
    }

    virtual StatusEnum prepareOpGpu(const GpuPrepareArgs& args,
                                    std::shared_ptr<const void>* prepared) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        ++_prepareCalls;
        const double time = args.query.time;
        const ViewIdx view = args.query.view;
        if (spinsInPrepare(time, view)) {
            _prepareSpinning = true;
            while (!args.aborted()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            _prepareSpinning = false;

            return eStatusFailed;
        }
        if (!drawsRects(time, view)) {
            return eStatusOK;
        }
        const float value = rectValue(time, view);
        {
            std::lock_guard<std::mutex> lock(_preparedMutex);
            const std::map<float, std::shared_ptr<const PreparedColour>>::const_iterator found = _prepared.find(value);
            if (found != _prepared.end()) {
                *prepared = found->second;

                return eStatusOK;
            }
        }
#ifdef NATRON_HAVE_GPU
        std::unique_ptr<gpu::GpuRecordContext> recorder = args.newComputeContext ? args.newComputeContext() : std::unique_ptr<gpu::GpuRecordContext>();
        if (!recorder) {
            return eStatusFailed;
        }
        const VkDeviceSize bytes = 4 * sizeof(float);
        gpu::GpuBuffer* filled = nullptr;
        if (!recorder->scratch(bytes, filled).ok() || !filled) {
            return recorder->ranOutOfMemory() ? eStatusOutOfMemory : eStatusFailed;
        }
        std::shared_ptr<gpu::GpuBuffer> staging = std::make_shared<gpu::GpuBuffer>();
        if (!gpu::GpuBuffer::createStaging(recorder->device(), bytes, gpu::kGpuBufferDefaultUsage, *staging).ok()) {
            return eStatusFailed;
        }
        // A stopped submit leaves the copy running, which must not write a freed buffer.
        recorder->hold(staging);
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        if (!recorder->fillBuffer(*filled, bytes, bits).ok() || !recorder->copyBuffer(*filled, 0, *staging, 0, bytes).ok()) {
            return eStatusFailed;
        }
        if (!recorder->submitAndWait(30'000'000'000ull, args.aborted).ok()) {
            return eStatusFailed;
        }
        ++_prepareSubmissions;
        PreparedColour colour;
        std::memcpy(&colour.value, staging->mapped(), sizeof(colour.value));
        std::shared_ptr<const PreparedColour> read = std::make_shared<const PreparedColour>(colour);
        {
            std::lock_guard<std::mutex> lock(_preparedMutex);
            _prepared[value] = read;
        }
        *prepared = read;

        return eStatusOK;
#else
        return eStatusFailed;
#endif
    }

    virtual bool getOpGpuInputLayer(int /*inputNb*/,
                                    const ImageLayerDesc& plane,
                                    double /*time*/,
                                    ViewIdx /*view*/,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        *layer = plane;

        return true;
    }

    virtual StatusEnum renderOpGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
#ifdef NATRON_HAVE_GPU
        const GpuImageView* source = args.inputAt(0, args.query.time);
        const GpuImageView& output = args.output;
        const RectI& rect = args.outputRect;
        if (!source || (source->nComps != 4) || ((source->byteOffset % sizeof(float)) != 0) || !output.buffer || (output.nComps != 4) || !output.bounds.contains(rect)) {
            return eStatusFailed;
        }
        if ((rect.width() <= 0) || (rect.height() <= 0)) {
            return eStatusOK;
        }
        const int tooLargeAbove = tooLargeAboveRows(args.query.time, args.query.view);
        if ((tooLargeAbove > 0) && (rect.height() > tooLargeAbove)) {
            args.context.reportRegionTooLarge();

            return eStatusFailed;
        }
        int tallest = _tallestRecordedRows.load();
        while ((rect.height() > tallest) && !_tallestRecordedRows.compare_exchange_weak(tallest, rect.height())) {
        }
        if (!drawsRects(args.query.time, args.query.view)) {
            if (!source->bounds.contains(rect)) {
                return eStatusFailed;
            }
            const std::vector<VkBufferCopy> rows = rowCopies(rect, *source, (VkDeviceSize)source->rowStrideFloats * sizeof(float), output);

            return args.context.copyBuffer(*source->buffer, *output.buffer, rows).ok() ? eStatusOK : eStatusFailed;
        }
        const std::shared_ptr<const PreparedColour> colour = std::static_pointer_cast<const PreparedColour>(args.prepared);
        if (!args.context.isRaster() || !colour) {
            return eStatusFailed;
        }

        const std::array<float, 12> quad = fullWindowQuad(rect);
        const std::array<float, 24> rectangles = rectTriangles(rect, args.query.mappedScale.toMipmapLevel());
        gpu::GpuBuffer* quadPositions = nullptr;
        gpu::GpuBuffer* rectPositions = nullptr;
        if (!args.context.scratch(sizeof(quad), quadPositions) || !quadPositions || !args.context.updateBuffer(*quadPositions, 0, std::as_bytes(std::span<const float>(quad))) || !args.context.scratch(sizeof(rectangles), rectPositions) || !rectPositions || !args.context.updateBuffer(*rectPositions, 0, std::as_bytes(std::span<const float>(rectangles)))) {
            return eStatusFailed;
        }

        std::unique_ptr<gpu::GpuTexture> texture;
        if (!gpu::GpuTexture::createAttachment(args.context.device(), (uint32_t)rect.width(), (uint32_t)rect.height(), 4, texture) || !texture) {
            return eStatusFailed;
        }
        const gpu::GpuTexture& attachment = *texture;
        args.context.hold(std::shared_ptr<gpu::GpuTexture>(std::move(texture)));

        RasterParams params {};
        params.viewport[0] = (float)rect.width();
        params.viewport[1] = (float)rect.height();
        params.origin[0] = rect.x1 - source->bounds.x1;
        params.origin[1] = rect.y1 - source->bounds.y1;
        params.sourceSize[0] = source->bounds.width();
        params.sourceSize[1] = source->bounds.height();
        params.sourceStride = (uint32_t)source->rowStrideFloats;
        params.sourceOffset = (uint32_t)(source->byteOffset / sizeof(float));
        const int extra = extraPasses(args.query.time, args.query.view);
        if (extra > 0) {
            std::unique_ptr<gpu::GpuTexture> scratchTexture;
            if (!gpu::GpuTexture::createAttachment(args.context.device(), (uint32_t)rect.width(), (uint32_t)rect.height(), 4, scratchTexture) || !scratchTexture) {
                return eStatusFailed;
            }
            const gpu::GpuTexture& scratchAttachment = *scratchTexture;
            args.context.hold(std::shared_ptr<gpu::GpuTexture>(std::move(scratchTexture)));
            params.mode = 1;
            for (int c = 0; c < 4; ++c) {
                params.colour[c] = 0.f;
            }
            for (int i = 0; i < extra; ++i) {
                if (!args.context.beginRaster(scratchAttachment, { 0.f, 0.f, 0.f, 0.f })
                    || !args.context.draw(gpu::GpuRasterId::region_raster_test, gpu::GpuRasterBlend::Additive, { quadPositions, source->buffer },
                                          std::as_bytes(std::span<const RasterParams>(&params, 1)), 6)
                    || !args.context.endRaster()
                    || !args.context.chargeWork(1)) {
                    return eStatusFailed;
                }
                ++_extraPassesRecorded;
            }
        }
        params.mode = 0;
        if (!args.context.beginRaster(attachment, { 0.f, 0.f, 0.f, 0.f }) || !args.context.draw(gpu::GpuRasterId::region_raster_test, gpu::GpuRasterBlend::Replace, { quadPositions, source->buffer }, std::as_bytes(std::span<const RasterParams>(&params, 1)), 6)) {
            return eStatusFailed;
        }
        params.mode = 1;
        for (int c = 0; c < 4; ++c) {
            params.colour[c] = colour->value;
        }
        if (!args.context.draw(gpu::GpuRasterId::region_raster_test, gpu::GpuRasterBlend::Additive, { rectPositions, source->buffer },
                               std::as_bytes(std::span<const RasterParams>(&params, 1)), 12)
            || !args.context.endRaster()) {
            return eStatusFailed;
        }

        return copyAttachmentToOutput(args, attachment);
#else
        Q_UNUSED(args);

        return eStatusFailed;
#endif
    }

    KnobBoolWPtr _drawRects;
    KnobDoubleWPtr _rectValue;
    KnobBoolWPtr _spinInPrepare;
    KnobIntWPtr _extraPasses;
    KnobIntWPtr _tooLargeAboveRows;
    std::atomic<int> _prepareCalls;
    std::atomic<int> _prepareSubmissions;
    std::atomic<bool> _prepareSpinning;
    std::atomic<int> _extraPassesRecorded;
    std::atomic<int> _tallestRecordedRows;
    std::mutex _preparedMutex;
    std::map<float, std::shared_ptr<const PreparedColour>> _prepared;
};

inline constexpr InputSpec kAuxPointInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Aux", .role = InputRole::Aux, .optional = true },
};

inline constexpr NodeSpec kAuxPointSpec = {
    .id = kTestPluginIDRasterAuxPoint,
    .label = "Test Raster Aux Point",
    .grouping = "Other/Test",
    .inputs = kAuxPointInputs,
};

/**
 * @brief A Point op adding Rect Value to every channel of its source inside each of kRects, so their overlap gains
 * twice that. With Custom GPU on, gpu() is Custom over 4 components, so the node built on it renders on the GPU with
 * its own draws; with it off, gpu() is none and the node stays on the CPU. Its own spec is a generator's.
 **/
struct RectsOp {
    struct Params {
        float value;
        bool custom;
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDRasterRectsGenerator,
        .label = "Test Raster Rects Generator",
        .grouping = "Other/Test",
    };

    static constexpr ImagePipelineSpec kPipeline = {
        .stages = {},
        .layers = LayerPolicy::none(),
        .op = OpKind::Point,
    };

    void createKnobs(KnobHolder* holder,
                     const KnobPagePtr& page)
    {
        KnobBoolPtr customKnob = AppManager::createKnob<KnobBool>(holder, std::string("Custom GPU"));
        customKnob->setName("customGpu");
        customKnob->setAnimationEnabled(false);
        customKnob->setDefaultValue(true);
        page->addKnob(customKnob);
        customGpu = customKnob;
        KnobDoublePtr valueKnob = AppManager::createKnob<KnobDouble>(holder, std::string("Rect Value"));
        valueKnob->setName("rectValue");
        valueKnob->setAnimationEnabled(false);
        valueKnob->setDefaultValue(1.);
        page->addKnob(valueKnob);
        rectValue = valueKnob;
    }

    Params bake(const KnobReader& reader) const
    {
        Params params;
        params.custom = reader.valueOr(customGpu, true);
        params.value = knobValueAsFloat(reader.valueOr(rectValue, 1.));

        return params;
    }

    bool isIdentity(const Params& /*params*/,
                    const PassContext& /*context*/) const
    {
        return false;
    }

    void row(const Params& params,
             const PassContext& context,
             const RowIO& io) const
    {
        const unsigned int mipmapLevel = context.scale.toMipmapLevel();
        const PixelRect rects[2] = { scaledRect(kRects[0], mipmapLevel), scaledRect(kRects[1], mipmapLevel) };
        const float* src = io.src[0];
        float* dst = io.dst;
        for (int i = 0; i < io.width; ++i) {
            const int x = io.x0 + i;
            float added = 0.f;
            for (const PixelRect& r : rects) {
                if ((x >= r.x1) && (x < r.x2) && (io.y >= r.y1) && (io.y < r.y2)) {
                    added += params.value;
                }
            }
            for (int c = 0; c < io.nComps; ++c) {
                dst[(std::size_t)i * io.nComps + c] = (src ? src[(std::size_t)i * io.nComps + c] : 0.f) + added;
            }
        }
    }

    GpuOpRef gpu(const Params& params,
                 const PassContext& /*context*/) const
    {
        return params.custom ? GpuOpRef::custom(GpuOpRef::componentsBit(4)) : GpuOpRef::none();
    }

    KnobBoolWPtr customGpu;
    KnobDoubleWPtr rectValue;
};

static_assert(ScaledPointOp<RectsOp>);

inline bool
canDrawRectsOnGpu(const GpuQuery& query)
{
#ifdef NATRON_HAVE_GPU
    return (query.bitDepth == eImageBitDepthFloat) && (query.nComps == 4) && !query.hasMask && deviceBlendsFloat();
#else
    Q_UNUSED(query);

    return false;
#endif
}

/**
 * @brief Draws over args.outputRect the sum of images, each with a full-window additive quad, and value inside each
 * of kRects with additive rectangles, then copies the attachment into args.output.
 **/
inline StatusEnum
drawRectsGpu(const GpuRenderArgs& args,
             const std::vector<const GpuImageView*>& images,
             float value)
{
#ifdef NATRON_HAVE_GPU
    const GpuImageView& output = args.output;
    const RectI& rect = args.outputRect;
    if (!output.buffer || (output.nComps != 4) || !output.bounds.contains(rect)) {
        return eStatusFailed;
    }
    for (const GpuImageView* image : images) {
        if (!image || !image->buffer || (image->nComps != 4) || ((image->byteOffset % sizeof(float)) != 0)) {
            return eStatusFailed;
        }
    }
    if ((rect.width() <= 0) || (rect.height() <= 0)) {
        return eStatusOK;
    }
    if (!args.context.isRaster()) {
        return eStatusFailed;
    }

    const std::array<float, 12> quad = fullWindowQuad(rect);
    const std::array<float, 24> rectangles = rectTriangles(rect, args.query.mappedScale.toMipmapLevel());
    gpu::GpuBuffer* quadPositions = nullptr;
    gpu::GpuBuffer* rectPositions = nullptr;
    if (!args.context.scratch(sizeof(quad), quadPositions) || !quadPositions || !args.context.updateBuffer(*quadPositions, 0, std::as_bytes(std::span<const float>(quad))) || !args.context.scratch(sizeof(rectangles), rectPositions) || !rectPositions || !args.context.updateBuffer(*rectPositions, 0, std::as_bytes(std::span<const float>(rectangles)))) {
        return eStatusFailed;
    }

    std::unique_ptr<gpu::GpuTexture> texture;
    if (!gpu::GpuTexture::createAttachment(args.context.device(), (uint32_t)rect.width(), (uint32_t)rect.height(), 4, texture) || !texture) {
        return eStatusFailed;
    }
    const gpu::GpuTexture& attachment = *texture;
    args.context.hold(std::shared_ptr<gpu::GpuTexture>(std::move(texture)));

    RasterParams params {};
    params.viewport[0] = (float)rect.width();
    params.viewport[1] = (float)rect.height();
    if (!args.context.beginRaster(attachment, { 0.f, 0.f, 0.f, 0.f })) {
        return eStatusFailed;
    }
    params.mode = 0;
    for (const GpuImageView* image : images) {
        params.origin[0] = rect.x1 - image->bounds.x1;
        params.origin[1] = rect.y1 - image->bounds.y1;
        params.sourceSize[0] = image->bounds.width();
        params.sourceSize[1] = image->bounds.height();
        params.sourceStride = (uint32_t)image->rowStrideFloats;
        params.sourceOffset = (uint32_t)(image->byteOffset / sizeof(float));
        if (!args.context.draw(gpu::GpuRasterId::region_raster_test, gpu::GpuRasterBlend::Additive, { quadPositions, image->buffer },
                               std::as_bytes(std::span<const RasterParams>(&params, 1)), 6)) {
            return eStatusFailed;
        }
    }
    params.mode = 1;
    for (int c = 0; c < 4; ++c) {
        params.colour[c] = value;
    }
    // A flat-colour draw reads no image, but the kernel's layout still binds one.
    gpu::GpuBuffer* unread = images.empty() ? quadPositions : images.front()->buffer;
    if (!args.context.draw(gpu::GpuRasterId::region_raster_test, gpu::GpuRasterBlend::Additive, { rectPositions, unread },
                           std::as_bytes(std::span<const RasterParams>(&params, 1)), 12)
        || !args.context.endRaster()) {
        return eStatusFailed;
    }

    return copyAttachmentToOutput(args, attachment);
#else
    Q_UNUSED(args);
    Q_UNUSED(images);
    Q_UNUSED(value);

    return eStatusFailed;
#endif
}

/**
 * @brief A generator drawing RectsOp's rectangles over black: on the GPU, with Custom GPU on, as draws of its own.
 **/
class RectsGeneratorNode
    : public GeneratorNode<RectsOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new RectsGeneratorNode(node);
    }

    explicit RectsGeneratorNode(NodePtr node)
        : GeneratorNode<RectsOp>(node)
    {
    }

    virtual void addAcceptedComponents(int /*inputNb*/,
                                       std::list<ImageLayerDesc>* comps) OVERRIDE FINAL
    {
        comps->push_back(ImageLayerDesc::getRGBAComponents());
    }

private:
    virtual bool opRendersCustomGpu() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool canRenderOpOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return canDrawRectsOnGpu(query);
    }

    virtual bool opGpuRecordsDraws(const GpuQuery& /*query*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual StatusEnum renderOpGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return drawRectsGpu(args, std::vector<const GpuImageView*>(), bakeParams(op(), args.query.time, args.query.view).value);
    }
};

/**
 * @brief RectsOp over a Source with an optional Aux input whose pixels are added too: on the CPU after the op's rows,
 * on the GPU, with Custom GPU on, by a full-window draw reading the Aux image the region hands over.
 **/
class AuxPointNode
    : public ImageNode<RectsOp, kAuxPointSpec> {
    typedef ImageNode<RectsOp, kAuxPointSpec> Base;

public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new AuxPointNode(node);
    }

    explicit AuxPointNode(NodePtr node)
        : Base(node)
    {
    }

    virtual void addAcceptedComponents(int /*inputNb*/,
                                       std::list<ImageLayerDesc>* comps) OVERRIDE FINAL
    {
        comps->push_back(ImageLayerDesc::getRGBAComponents());
    }

protected:
    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        const StatusEnum status = Base::renderOp(args, plan);
        if (status != eStatusOK) {
            return status;
        }
        for (const std::pair<ImageLayerDesc, ImagePtr>& output : args.outputLayers) {
            const ImagePtr& dst = output.second;
            if (!dst || (dst->getBitDepth() != eImageBitDepthFloat) || (dst->getComponentsCount() != 4)) {
                return eStatusFailed;
            }
            const ImagePtr aux = fetchInputAt(1, args.time, args, &output.first);
            if (!aux) {
                continue;
            }
            if (aux->getBitDepth() != eImageBitDepthFloat) {
                return eStatusFailed;
            }
            const int auxComps = std::min(4, (int)aux->getComponentsCount());
            Image::ReadAccess auxAccess(aux->getReadRights());
            Image::WriteAccess dstAccess(dst.get());
            for (int y = args.roi.y1; y < args.roi.y2; ++y) {
                for (int x = args.roi.x1; x < args.roi.x2; ++x) {
                    float* pixel = (float*)dstAccess.pixelAt(x, y);
                    const float* in = (const float*)auxAccess.pixelAt(x, y);
                    if (!pixel) {
                        return eStatusFailed;
                    }
                    for (int c = 0; in && (c < auxComps); ++c) {
                        pixel[c] += in[c];
                    }
                }
            }
        }

        return eStatusOK;
    }

private:
    virtual bool opRendersCustomGpu() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool canRenderOpOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return canDrawRectsOnGpu(query);
    }

    virtual bool opGpuRecordsDraws(const GpuQuery& /*query*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool getOpGpuInputLayer(int /*inputNb*/,
                                    const ImageLayerDesc& plane,
                                    double /*time*/,
                                    ViewIdx /*view*/,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        *layer = plane;

        return true;
    }

    virtual StatusEnum renderOpGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        std::vector<const GpuImageView*> images;
        for (int inputNb = 0; inputNb < 2; ++inputNb) {
            const GpuImageView* image = args.inputAt(inputNb, args.query.time);
            if (image) {
                images.push_back(image);
            }
        }

        return drawRectsGpu(args, images, bakeParams(op(), args.query.time, args.query.view).value);
    }
};

} // namespace RasterRegionTest

/**
 * @brief Registers the raster region test plug-ins, once per process.
 **/
inline void
registerRasterRegionTestPluginOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        MultiTimeTest::registerPlugin<RasterRegionTest::RasterRegionTestEffect>();
        MultiTimeTest::registerPlugin<RasterRegionTest::RectsGeneratorNode>();
        MultiTimeTest::registerPlugin<RasterRegionTest::AuxPointNode>();
    });
}

NATRON_NAMESPACE_EXIT

#endif // Tests_RasterRegionTestEffect_h
