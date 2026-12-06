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

#include "EdgeDistort.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/GpuWeight.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/BlurKernels.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Filter/EdgePush.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectD.h"
#include "Engine/TimeLine.h"

#ifdef NATRON_HAVE_GPU
#include <initializer_list>
#include <span>

#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/WholeFrame.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
// Red, green, blue and alpha: the source planes the warp reads.
const int kNPlanes = 4;
const int kAlphaPlane = 3;
const int kPlateComps = 3;

// The size the Blur knob gives is about 2.4 standard deviations, as the Blur node's.
const double kBlurSizePerSigma = 2.4;

// Sizes past any image, so that the conversions to int stay defined.
const double kMaxSizePixels = (double)(1 << 24);

using EdgePushFill::straightColour;

// The matte the displacement follows: the eroded matte value itself, which a threshold of 0.5 and
// a softness of 1 pass through unchanged.
EdgeFillParams
displacementMatteParams(const EdgeFillParams& fill)
{
    EdgeFillParams matte = fill;

    matte.threshold = 0.5;
    matte.softness = 1.;

    return matte;
}

PassList
distortPasses(const EdgeFillParams& fill,
              const EdgeDistortGeometry& geometry,
              const WholeFrameCache::Result& warped = WholeFrameCache::Result(),
              const RectI& extent = RectI(0, 0, 0, 0))
{
    PassList list = EdgePushFill::compositePasses(fill, warped, extent);
    Pass halo = Pass::gather(geometry.halo, geometry.halo, false /*perPlane*/, std::function<PassRowFn(const PassScratch&)>());

    halo.growX = geometry.amountPixelsX;
    halo.growY = geometry.amountPixelsY;
    list.passes.push_back(std::move(halo));

    return list;
}

// The displacement's last step, shared by both of its sources: its length, y measured in the
// pixels of x, held to amount, the largest length along x.
inline void
finishDisplacement(float amount,
                   float aspect,
                   float* dx,
                   float* dy)
{
    if (!std::isfinite(*dx) || !std::isfinite(*dy)) {
        *dx = 0.f;
        *dy = 0.f;

        return;
    }
    const float w = (*dy) * aspect;
    const float length2 = (*dx) * (*dx) + w * w;
    if (length2 > amount * amount) {
        const float s = amount / std::sqrt(length2);
        *dx *= s;
        *dy *= s;
    }
}

inline float
clampJacobian(float v)
{
    return std::min(std::max(v, -EdgeDistortWarp::kMaxJacobian), EdgeDistortWarp::kMaxJacobian);
}

#ifdef NATRON_HAVE_GPU
// Mirrors EdgeDistortParams in Kernels/edgedistort.slang.
struct EdgeDistortGpuParams {
    int32_t domX1 = 0;
    int32_t domY1 = 0;
    uint32_t domWidth = 0;
    uint32_t domHeight = 0;
    uint32_t flags = 0;
    uint32_t radiusX = 0;
    uint32_t radiusY = 0;
    uint32_t bandFirstRow = 0;
    float gainX = 0.f;
    float gainY = 0.f;
    float amountX = 0.f;
    float amountY = 0.f;
    float aspect = 1.f;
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
    int32_t outX1 = 0;
    int32_t outY1 = 0;
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    uint32_t dstOffset = 0;
    uint32_t dstStride = 0;
    uint32_t dstChannels = 0;
    uint32_t pad = 0;
};
static_assert(sizeof(EdgeDistortGpuParams) == 128);

// Mirrored in Kernels/edgedistort.slang.
const uint32_t kFlagSourcePremultiplied = 1;
const uint32_t kFlagPremultiplyOutput = 2;
const uint32_t kFlagClamp = 4;
const uint32_t kFlagJacobian = 8;
const uint32_t kFlagVector = 16;
const uint32_t kFlagPassThrough = 32;

// The workgroup height of every kernel, which a band of rows is a multiple of.
const uint32_t kRowsPerWorkgroup = 8;

// The plate's floats a pixel on the device, padded to four for aligned reads.
const uint32_t kGpuPlateComps = 4;

// Every kernel of Kernels/edgedistort.slang binds these, in this order.
struct EdgeDistortGpuBuffers {
    const gpu::GpuBuffer* source = nullptr;
    const gpu::GpuBuffer* weights = nullptr;
    const gpu::GpuBuffer* in = nullptr;
    const gpu::GpuBuffer* aux = nullptr;
    const gpu::GpuBuffer* out = nullptr;
};

bool
dispatchEdgeDistort(gpu::GpuRecordContext& ctx,
                    gpu::GpuKernelId kernel,
                    const EdgeDistortGpuBuffers& b,
                    const EdgeDistortGpuParams& p,
                    uint32_t width,
                    uint32_t height)
{
    if (!width || !height) {
        return true;
    }

    return (bool)ctx.dispatch(kernel, { b.source, b.weights, b.in, b.aux, b.out }, p, { width, height, 1 });
}

// The image fields of p for view, which reads 0 past its bounds; none for a view without pixels.
bool
setGpuSource(const GpuImageView& view,
             EdgeDistortGpuParams* p)
{
    p->srcX1 = 0;
    p->srcY1 = 0;
    p->srcX2 = 0;
    p->srcY2 = 0;
    p->srcOffset = 0;
    p->srcStride = 0;
    p->srcChannels = 0;
    if (!EdgeFillKit::gpuViewHasPixels(view)) {
        return true;
    }
    if (!EdgeFillKit::gpuViewFloatIndex(view, view.bounds.x1, view.bounds.y1, &p->srcOffset)) {
        return false;
    }
    p->srcX1 = view.bounds.x1;
    p->srcY1 = view.bounds.y1;
    p->srcX2 = view.bounds.x2;
    p->srcY2 = view.bounds.y2;
    p->srcStride = (uint32_t)view.rowStrideFloats;
    p->srcChannels = (uint32_t)view.nComps;

    return true;
}

// Records renderOp()'s colour output into io.filtered over io.output: the matte over the domain
// (EdgeFillKit's weights with the displacement's threshold and softness), its blur along the
// rows then the columns, the displacement, the straight plate, then the warp with the composite.
// Every dispatch covers bands of rows, each sized to hold about batchWork() of its reads, which
// an abort can fall between. Without four processed channels the source passes through as on the
// CPU.
StatusEnum
recordEdgeDistortGpu(const PassGpuIO& io,
                     const EdgeFillParams& fill,
                     const std::array<double, 3>& luma,
                     const EdgeDistortGeometry& geometry,
                     const EdgeDistortWarp::Axis& xAxis,
                     const EdgeDistortWarp::Axis& yAxis,
                     const Resampler::FilterSpec& filter,
                     bool clamp,
                     bool matteConnected,
                     bool vectorConnected)
{
    gpu::GpuRecordContext& ctx = io.context;
    const RectI& domain = io.domain;
    const bool warps = (io.nComps == kNPlanes) && io.channels.all() && !PassExec::isEmptyRect(domain) && domain.contains(io.output);

    if (!EdgeFillKit::gpuViewHasPixels(io.filtered) || !io.filtered.bounds.contains(io.output) || PassExec::isEmptyRect(io.output)) {
        return eStatusFailed;
    }

    EdgeDistortGpuParams p;
    p.flags = (fill.sourcePremultiplied ? kFlagSourcePremultiplied : 0u) | (fill.premultiplyOutput ? kFlagPremultiplyOutput : 0u);
    if (!setGpuSource(io.source, &p)) {
        return eStatusFailed;
    }
    p.dstStride = (uint32_t)io.filtered.rowStrideFloats;
    p.dstChannels = (uint32_t)io.filtered.nComps;
    p.outX1 = io.output.x1;
    p.outWidth = (uint32_t)io.output.width();

    gpu::GpuBuffer* dummy = nullptr;
    const std::vector<uint32_t> zero(1, 0u);
    if (!ctx.scratch((VkDeviceSize)zero.size() * sizeof(uint32_t), dummy) || !dummy || !ctx.updateBuffer(*dummy, 0, std::as_bytes(std::span<const uint32_t>(zero.data(), zero.size())))) {
        return eStatusFailed;
    }
    const gpu::GpuBuffer* sourceBuffer = EdgeFillKit::gpuViewHasPixels(io.source) ? io.source.buffer : dummy;

    EdgeDistortGpuBuffers b;
    b.source = sourceBuffer;
    b.weights = dummy;
    b.in = dummy;
    b.aux = dummy;
    b.out = io.filtered.buffer;

    // The rows of a band of `height` rows of `width` pixels that each read `reads` values.
    auto bandRowsFor = [&](uint32_t width,
                           uint32_t height,
                           uint64_t reads) {
        const uint64_t fitting = std::min<uint64_t>(ctx.batchWork() / std::max<uint64_t>((uint64_t)width * reads, 1), height);

        return std::max((uint32_t)fitting / kRowsPerWorkgroup, 1u) * kRowsPerWorkgroup;
    };

    const uint32_t outHeight = (uint32_t)io.output.height();
    uint64_t taps = 1;
    if (warps) {
        const uint64_t perAxis = (uint64_t)std::max(Resampler::filterTaps(filter), 1);
        taps = perAxis * perAxis;
    }
    const uint32_t warpRows = bandRowsFor(p.outWidth, outHeight, taps);
    auto recordWarpBands = [&](EdgeDistortGpuParams warp) -> bool {
        for (uint32_t first = 0; first < outHeight; first += warpRows) {
            const uint32_t rows = std::min(warpRows, outHeight - first);
            EdgeDistortGpuParams band = warp;
            band.outY1 = io.output.y1 + (int)first;
            band.outHeight = rows;
            if (!EdgeFillKit::gpuViewFloatIndex(io.filtered, io.output.x1, band.outY1, &band.dstOffset)) {
                return false;
            }
            if (!dispatchEdgeDistort(ctx, gpu::GpuKernelId::edgedistort_warp, b, band, band.outWidth, rows)) {
                return false;
            }
            ctx.computeBarrier();
            if (!ctx.chargeWork((uint64_t)band.outWidth * rows * taps)) {
                return false;
            }
        }

        return true;
    };

    if (!warps) {
        p.flags |= kFlagPassThrough;

        return recordWarpBands(p) ? eStatusOK : eStatusFailed;
    }

    const uint64_t pixels = (uint64_t)domain.width() * (uint64_t)domain.height();
    if (pixels * kGpuPlateComps > UINT32_MAX) {
        return eStatusFailed;
    }
    p.domX1 = domain.x1;
    p.domY1 = domain.y1;
    p.domWidth = (uint32_t)domain.width();
    p.domHeight = (uint32_t)domain.height();
    p.radiusX = (uint32_t)(xAxis.weights.size() - 1);
    p.radiusY = (uint32_t)(yAxis.weights.size() - 1);
    p.gainX = xAxis.gain;
    p.gainY = yAxis.gain;
    p.amountX = xAxis.amount;
    p.amountY = yAxis.amount;
    p.aspect = (float)geometry.aspect;
    const bool jacobian = (filter.filter != Resampler::eFilterImpulse);
    p.flags |= ((clamp && Resampler::filterHonoursClamp(filter.filter)) ? kFlagClamp : 0u) | (jacobian ? kFlagJacobian : 0u);
    p.filter = (uint32_t)filter.filter;
    p.lobes = filter.lobes;
    p.B = (float)filter.B;
    p.C = (float)filter.C;

    // The domain's dispatches, each over bands of the domain's rows whose pixels read `reads`
    // values.
    auto recordDomainBands = [&](gpu::GpuKernelId kernel,
                                 const EdgeDistortGpuBuffers& buffers,
                                 const EdgeDistortGpuParams& params,
                                 uint64_t reads) -> bool {
        const uint32_t bandRows = bandRowsFor(params.domWidth, params.domHeight, reads);
        for (uint32_t first = 0; first < params.domHeight; first += bandRows) {
            const uint32_t rows = std::min(bandRows, params.domHeight - first);
            EdgeDistortGpuParams band = params;
            band.bandFirstRow = first;
            if (!dispatchEdgeDistort(ctx, kernel, buffers, band, band.domWidth, rows)) {
                return false;
            }
            ctx.computeBarrier();
            if (!ctx.chargeWork((uint64_t)band.domWidth * rows * reads)) {
                return false;
            }
        }

        return true;
    };

    gpu::GpuBuffer* displacement = nullptr;
    gpu::GpuBuffer* plate = nullptr;
    if (!ctx.scratch((VkDeviceSize)pixels * 2 * sizeof(float), displacement) || !displacement || !ctx.scratch((VkDeviceSize)pixels * kGpuPlateComps * sizeof(float), plate) || !plate) {
        return eStatusFailed;
    }

    EdgeDistortGpuParams displace = p;
    EdgeDistortGpuBuffers db = b;
    db.out = displacement;
    if (vectorConnected) {
        const GpuImageView vector = (kEdgeDistortInputVector < (int)io.inputs.size()) ? io.inputs[kEdgeDistortInputVector] : GpuImageView();
        if (!setGpuSource(vector, &displace)) {
            return eStatusFailed;
        }
        displace.flags |= kFlagVector;
        db.source = EdgeFillKit::gpuViewHasPixels(vector) ? vector.buffer : dummy;
    } else {
        gpu::GpuBuffer* matte = nullptr;
        gpu::GpuBuffer* rows = nullptr;
        gpu::GpuBuffer* weights = nullptr;
        if (!ctx.scratch((VkDeviceSize)pixels * sizeof(float), matte) || !matte || !ctx.scratch((VkDeviceSize)pixels * sizeof(float), rows) || !rows) {
            return eStatusFailed;
        }
        // The weights along x, then along y.
        std::vector<float> axisWeights = xAxis.weights;
        axisWeights.insert(axisWeights.end(), yAxis.weights.begin(), yAxis.weights.end());
        if (!ctx.scratch((VkDeviceSize)axisWeights.size() * sizeof(float), weights) || !weights || !ctx.updateBuffer(*weights, 0, std::as_bytes(std::span<const float>(axisWeights.data(), axisWeights.size())))) {
            return eStatusFailed;
        }
        const GpuImageView matteView = (kEdgeDistortInputMatte < (int)io.inputs.size()) ? io.inputs[kEdgeDistortInputMatte] : GpuImageView();
        if (!EdgeFillKit::recordWeightsGpu(ctx, displacementMatteParams(fill), luma.data(), domain, io.source, kAlphaPlane, matteView, *matte, geometry.erodeX, geometry.erodeY, matteConnected)) {
            return eStatusFailed;
        }
        ctx.computeBarrier();

        EdgeDistortGpuBuffers blur = b;
        blur.weights = weights;
        blur.in = matte;
        blur.out = rows;
        if (!recordDomainBands(gpu::GpuKernelId::edgedistort_blurx, blur, p, (uint64_t)p.radiusX + 1)) {
            return eStatusFailed;
        }
        blur.in = rows;
        blur.out = matte;
        if (!recordDomainBands(gpu::GpuKernelId::edgedistort_blury, blur, p, (uint64_t)p.radiusY + 1)) {
            return eStatusFailed;
        }
        db.in = matte;
    }
    if (!recordDomainBands(gpu::GpuKernelId::edgedistort_displace, db, displace, 1)) {
        return eStatusFailed;
    }

    EdgeDistortGpuBuffers pb = b;
    pb.out = plate;
    if (!recordDomainBands(gpu::GpuKernelId::edgedistort_plate, pb, p, 1)) {
        return eStatusFailed;
    }

    b.in = displacement;
    b.aux = plate;

    return recordWarpBands(p) ? eStatusOK : eStatusFailed;
} // recordEdgeDistortGpu
#endif // NATRON_HAVE_GPU
} // anonymous namespace

void
EdgeDistortWarp::blurWeights(double sigma,
                             double amount,
                             std::vector<float>* weights,
                             float* gain)
{
    *weights = BlurKernels::LineFilter::firGaussianWeights(sigma);
    if (weights->empty()) {
        weights->assign(1, 1.f);
    }
    const double w0 = (double)(*weights)[0];
    const double w1 = (weights->size() > 1) ? (double)(*weights)[1] : 0.;
    // The central difference of a blurred unit step peaks, on the pixels either side of the step,
    // at half the two central weights.
    const double peak = 0.5 * (w0 + w1);

    *gain = (peak > 0.) ? (float)(amount / peak) : 0.f;
}

EdgeDistortWarp::Axis
EdgeDistortWarp::axis(double sigma,
                      double amount)
{
    Axis a;

    blurWeights(sigma, amount, &a.weights, &a.gain);
    a.amount = (float)amount;

    return a;
}

bool
EdgeDistortWarp::displacement(const RectI& domain,
                              const float* matte,
                              const EdgeFillMatte* vector,
                              const Axis& xAxis,
                              const Axis& yAxis,
                              float aspect,
                              int nThreads,
                              RenderCancellation& cancel,
                              std::vector<float>* result)
{
    const int width = domain.width();
    const int height = domain.height();
    const std::size_t pixels = (std::size_t)width * (std::size_t)height;

    result->assign(pixels * 2, 0.f);
    if (!width || !height) {
        return true;
    }

    if (vector) {
        const bool hasVector = (vector->nComps >= 2) && !vector->pixels.empty();
        return EdgeFillKit::forEachRow(height, (std::size_t)width, nThreads, cancel, [&](int row) {
            const int y = domain.y1 + row;
            float* out = result->data() + (std::size_t)row * width * 2;
            for (int i = 0; i < width; ++i) {
                const int x = domain.x1 + i;
                float u = 0.f;
                float v = 0.f;
                if (hasVector && (x >= vector->bounds.x1) && (x < vector->bounds.x2) && (y >= vector->bounds.y1) && (y < vector->bounds.y2)) {
                    const float* px = vector->pixels.data() + ((std::size_t)(y - vector->bounds.y1) * vector->bounds.width() + (std::size_t)(x - vector->bounds.x1)) * vector->nComps;
                    u = px[0];
                    v = px[1];
                }
                float dx = xAxis.amount * u;
                float dy = yAxis.amount * v;
                finishDisplacement(xAxis.amount, aspect, &dx, &dy);
                out[2 * i] = dx;
                out[2 * i + 1] = dy;
            }
        });
    }

    const std::vector<float>& weightsX = xAxis.weights;
    const std::vector<float>& weightsY = yAxis.weights;
    const int radiusX = (int)weightsX.size() - 1;
    const int radiusY = (int)weightsY.size() - 1;
    std::vector<float> rows(pixels);
    std::vector<float> blurred(pixels);
    if (!EdgeFillKit::forEachRow(height, (std::size_t)width * (std::size_t)(radiusX + 1), nThreads, cancel, [&](int row) {
            const float* in = matte + (std::size_t)row * width;
            float* out = rows.data() + (std::size_t)row * width;
            for (int x = 0; x < width; ++x) {
                float acc = weightsX[0] * in[x];
                for (int k = 1; k <= radiusX; ++k) {
                    acc += weightsX[k] * (in[std::max(x - k, 0)] + in[std::min(x + k, width - 1)]);
                }
                out[x] = acc;
            }
        })) {
        return false;
    }
    if (!EdgeFillKit::forEachRow(height, (std::size_t)width * (std::size_t)(radiusY + 1), nThreads, cancel, [&](int row) {
            float* out = blurred.data() + (std::size_t)row * width;
            for (int x = 0; x < width; ++x) {
                float acc = weightsY[0] * rows[(std::size_t)row * width + x];
                for (int k = 1; k <= radiusY; ++k) {
                    const std::size_t below = (std::size_t)std::max(row - k, 0) * width + x;
                    const std::size_t above = (std::size_t)std::min(row + k, height - 1) * width + x;
                    acc += weightsY[k] * (rows[below] + rows[above]);
                }
                out[x] = acc;
            }
        })) {
        return false;
    }

    return EdgeFillKit::forEachRow(height, (std::size_t)width, nThreads, cancel, [&](int row) {
        const float* b = blurred.data();
        const std::size_t below = (std::size_t)std::max(row - 1, 0) * width;
        const std::size_t here = (std::size_t)row * width;
        const std::size_t above = (std::size_t)std::min(row + 1, height - 1) * width;
        float* out = result->data() + here * 2;
        for (int x = 0; x < width; ++x) {
            const float gx = (b[here + std::min(x + 1, width - 1)] - b[here + std::max(x - 1, 0)]) * 0.5f;
            const float gy = (b[above + x] - b[below + x]) * 0.5f;
            float dx = xAxis.gain * gx;
            float dy = yAxis.gain * gy;
            finishDisplacement(xAxis.amount, aspect, &dx, &dy);
            out[2 * x] = dx;
            out[2 * x + 1] = dy;
        }
    });
} // EdgeDistortWarp::displacement

bool
EdgeDistortWarp::warp(const RectI& domain,
                      const RectI& window,
                      const float* plate,
                      const std::vector<float>& displacement,
                      const Resampler::FilterSpec& filter,
                      bool clamp,
                      int nThreads,
                      RenderCancellation& cancel,
                      std::vector<float>* result)
{
    const int width = window.width();
    const int height = window.height();
    const std::size_t planePixels = (std::size_t)width * (std::size_t)height;

    result->assign(planePixels * kPlateComps, 0.f);
    if (!width || !height || !domain.contains(window)) {
        return true;
    }
    const int domWidth = domain.width();
    const Resampler::SourceImage source(plate, domain, kPlateComps);
    const bool jacobian = (filter.filter != Resampler::eFilterImpulse);
    const uint64_t perAxis = (uint64_t)std::max(Resampler::filterTaps(filter), 1);

    return EdgeFillKit::forEachRow(height, (std::size_t)width * perAxis * perAxis, nThreads, cancel, [&](int row) {
        const int y = window.y1 + row;
        const int yBelow = std::max(y - 1, domain.y1) - domain.y1;
        const int yAbove = std::min(y + 1, domain.y2 - 1) - domain.y1;
        const int yHere = y - domain.y1;
        std::vector<int> moved;
        std::vector<float> sx;
        std::vector<float> sy;
        std::vector<float> jacobians;
        moved.reserve(width);
        sx.reserve(width);
        sy.reserve(width);
        if (jacobian) {
            jacobians.reserve((std::size_t)width * 4);
        }
        auto d = [&](int dxIndex, int dyIndex, int c) {
            return displacement[((std::size_t)dyIndex * domWidth + (std::size_t)dxIndex) * 2 + c];
        };
        const std::size_t outRow = (std::size_t)row * width;
        for (int i = 0; i < width; ++i) {
            const int x = window.x1 + i;
            const int xHere = x - domain.x1;
            const float dx = d(xHere, yHere, 0);
            const float dy = d(xHere, yHere, 1);
            if ((dx == 0.f) && (dy == 0.f)) {
                const float* px = plate + ((std::size_t)yHere * domWidth + (std::size_t)xHere) * kPlateComps;
                for (int c = 0; c < kPlateComps; ++c) {
                    (*result)[(std::size_t)c * planePixels + outRow + i] = px[c];
                }
                continue;
            }
            moved.push_back(i);
            sx.push_back(((float)x + 0.5f) + dx);
            sy.push_back(((float)y + 0.5f) + dy);
            if (jacobian) {
                const int xLeft = std::max(x - 1, domain.x1) - domain.x1;
                const int xRight = std::min(x + 1, domain.x2 - 1) - domain.x1;
                jacobians.push_back(clampJacobian(1.f + (d(xRight, yHere, 0) - d(xLeft, yHere, 0)) * 0.5f));
                jacobians.push_back(clampJacobian((d(xHere, yAbove, 0) - d(xHere, yBelow, 0)) * 0.5f));
                jacobians.push_back(clampJacobian((d(xRight, yHere, 1) - d(xLeft, yHere, 1)) * 0.5f));
                jacobians.push_back(clampJacobian(1.f + (d(xHere, yAbove, 1) - d(xHere, yBelow, 1)) * 0.5f));
            }
        }
        if (moved.empty()) {
            return;
        }
        const int n = (int)moved.size();
        std::vector<float> sampled((std::size_t)n * kPlateComps);
        Resampler::resampleRowFromCoords(source, sx.data(), sy.data(), jacobian ? jacobians.data() : nullptr, n, filter, clamp, EdgeMode::Black, Resampler::eWrapNone, Resampler::eWrapNone, sampled.data(), kPlateComps, &domain);
        for (int j = 0; j < n; ++j) {
            for (int c = 0; c < kPlateComps; ++c) {
                (*result)[(std::size_t)c * planePixels + outRow + moved[j]] = sampled[(std::size_t)j * kPlateComps + c];
            }
        }
    });
} // EdgeDistortWarp::warp

void
EdgeDistortOp::createKnobs(KnobHolder* holder,
                           const KnobPagePtr& page)
{
    this->holder = holder;
    fillKnobs.createMatteKnobs(holder, page);

    KnobDoublePtr amountKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Amount"));
    amountKnob->setName(kEdgeDistortParamAmount);
    amountKnob->setValueRole(eValueRoleSize);
    amountKnob->setHintToolTip(EffectInstance::tr("The longest displacement, in pixels: how far a hard edge of the matte pulls its colour outwards, and with the Vector input, the length a vector of length 1 moves a pixel. The output region grows by it. The size follows the render scale. 0 leaves the image unchanged."));
    amountKnob->setSpatial(true);
    amountKnob->setMinimum(0.);
    amountKnob->setDisplayMinimum(0.);
    amountKnob->setDisplayMaximum(100.);
    amountKnob->setIncrement(0.1);
    amountKnob->setDecimals(1);
    amountKnob->setDefaultValue(10.);
    page->addKnob(amountKnob);
    amount = amountKnob;

    KnobDoublePtr blurKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Blur"));
    blurKnob->setName(kEdgeDistortParamBlur);
    blurKnob->setValueRole(eValueRoleSize);
    blurKnob->setHintToolTip(EffectInstance::tr("The size, in pixels, of the Gaussian the matte is blurred with before its slope is taken: a larger Blur moves pixels further from the edge, less steeply. The size follows the render scale. Unused with the Vector input."));
    blurKnob->setSpatial(true);
    blurKnob->setMinimum(0.);
    blurKnob->setDisplayMinimum(0.);
    blurKnob->setDisplayMaximum(100.);
    blurKnob->setIncrement(0.1);
    blurKnob->setDecimals(1);
    blurKnob->setDefaultValue(10.);
    page->addKnob(blurKnob);
    blur = blurKnob;

    KnobChoicePtr filterKnob = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr(kResamplerParamFilterTypeLabel));
    filterKnob->setName(kResamplerParamFilterType);
    filterKnob->setHintToolTip(EffectInstance::tr("The filter the source is sampled with at the displaced positions. Some filters may produce values outside of the initial range (*) or modify the values even if there is no movement (+); a pixel that is not moved keeps its colour whatever the filter."));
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

    fillKnobs.createOutputKnobs(holder, page);
} // EdgeDistortOp::createKnobs

EdgeDistortOp::Params
EdgeDistortOp::bake(const KnobReader& reader) const
{
    Params params;

    params.fill = fillKnobs.read(reader);
    params.amount = reader.value(amount);
    params.blur = reader.value(blur);
    params.filter = filterKnobs.read(reader);
    params.clamp = reader.value(clamp);

    return params;
}

bool
EdgeDistortOp::isIdentity(const Params& /*params*/,
                          const PassContext& /*context*/) const
{
    return false;
}

EdgeDistortGeometry
EdgeDistortOp::geometry(const Params& params,
                        const PassContext& context)
{
    EdgeDistortGeometry g;
    const OfxPointD rs = context.scale.toOfxPointD();
    const double par = context.pixelAspectRatio;
    // As EdgeFillKit::erodeRadii() sizes the erosion.
    const double amountX = rs.x * (params.amount / par);
    const double amountY = rs.y * params.amount;
    const double sigmaX = rs.x * (params.blur / par) / kBlurSizePerSigma;
    const double sigmaY = rs.y * params.blur / kBlurSizePerSigma;
    auto bounded = [](double v) {
        return (v > 0.) ? std::min(v, kMaxSizePixels) : 0.;
    };

    g.amountX = bounded(amountX);
    g.amountY = bounded(amountY);
    g.amountPixelsX = (int)std::ceil(g.amountX);
    g.amountPixelsY = (int)std::ceil(g.amountY);
    g.aspect = ((par > 0.) && std::isfinite(par)) ? (1. / par) : 1.;
    g.sigmaX = bounded(sigmaX);
    g.sigmaY = bounded(sigmaY);
    g.blurRadiusX = BlurKernels::LineFilter::firGaussianRadius(g.sigmaX);
    g.blurRadiusY = BlurKernels::LineFilter::firGaussianRadius(g.sigmaY);
    EdgeFillKit::erodeRadii(params.fill, context.scale, context.pixelAspectRatio, &g.erodeX, &g.erodeY);
    const double erodeReach = std::min(std::max(std::fabs(g.erodeX), std::fabs(g.erodeY)), kMaxSizePixels);
    const int erode = std::isfinite(erodeReach) ? (int)std::ceil(erodeReach) : 0;
    // The resampling footprint, from the filter's radius widened by a Jacobian row whose entries
    // are each at most kMaxJacobian, with a pixel to spare either side for the taps' rounding.
    const double filterRadius = std::max(params.filter.radius(), 0.5);
    const int footprint = (int)std::ceil(filterRadius * 2. * (double)EdgeDistortWarp::kMaxJacobian) + 2;
    // The displacement of a pixel reads the blurred matte one pixel either side, and the
    // Jacobian the displacements one pixel either side.
    const int matteReach = std::max(g.blurRadiusX, g.blurRadiusY) + erode + 2;

    g.halo = std::max(std::max(g.amountPixelsX, g.amountPixelsY) + footprint, matteReach) + 1;

    return g;
}

PassList
EdgeDistortOp::passes(const Params& params,
                      const PassContext& context) const
{
    const EdgeDistortGeometry g = geometry(params, context);
    PassList list = distortPasses(params.fill, g);
#ifdef NATRON_HAVE_GPU
    std::array<double, 3> luma;
    EdgeFillKit::workingLuma(holder ? holder->getApp() : AppInstancePtr(), luma.data());
    const bool erodes = EdgeFillKit::canErodeOnGpu(g.erodeX, g.erodeY);
    const KnobHolder* node = holder;
    const int halo = g.halo;
    // The edge mask is computed from the source's colour planes, which a query for its own plane
    // does not read. The plate, kGpuPlateComps floats a pixel of the domain, is the largest buffer
    // the recorder allocates, and the domain is at most the region of definition grown by the
    // halo; a region the device cannot bind renders on the CPU.
    list.gpuAccepts = [erodes, node, halo](const GpuQuery& query) {
        if (!erodes || !query.plane.isColorLayer()) {
            return false;
        }
        // Reading the region of definition does not change the node.
        EffectInstance* effect = const_cast<EffectInstance*>(dynamic_cast<const EffectInstance*>(node));
        RectI rod;
        if (!effect || !EdgeFillKit::fillExtentPixels(*effect, query.time, query.view, query.mappedScale, &rod)) {
            return false;
        }
        auto grown = [halo](int v, int sign) {
            return (int)std::min<int64_t>(std::max<int64_t>((int64_t)v + sign * (int64_t)halo, INT_MIN), INT_MAX);
        };
        const RectI domain(grown(rod.x1, -1), grown(rod.y1, -1), grown(rod.x2, 1), grown(rod.y2, 1));

        return wholeFrameFitsGpu(domain, kGpuPlateComps, query.maxScratchBytes);
    };
    const EdgeDistortWarp::Axis xAxis = EdgeDistortWarp::axis(g.sigmaX, g.amountX);
    const EdgeDistortWarp::Axis yAxis = EdgeDistortWarp::axis(g.sigmaY, g.amountY);
    // Whether the Matte and Vector inputs are connected, which a view with no pixels cannot tell
    // from a missing one.
    const EffectInstance* effect = dynamic_cast<const EffectInstance*>(holder);
    const bool matteConnected = effect && (effect->getInput(kEdgeDistortInputMatte) != nullptr);
    const bool vectorConnected = effect && (effect->getInput(kEdgeDistortInputVector) != nullptr);
    const EdgeFillParams fill = params.fill;
    const Resampler::FilterSpec spec = params.filter;
    const bool clampOn = params.clamp;
    list.gpu = [fill, luma, g, xAxis, yAxis, spec, clampOn, matteConnected, vectorConnected](const PassGpuIO& io) {
        return recordEdgeDistortGpu(io, fill, luma, g, xAxis, yAxis, spec, clampOn, matteConnected, vectorConnected);
    };
#endif

    return list;
}

std::optional<GpuWeight>
EdgeDistortOp::gpuWeight(const Params& params,
                         const PassContext& context) const
{
    const EdgeDistortGeometry g = geometry(params, context);

    return gpuSizeScaledWeight((double)std::max({ g.blurRadiusX, g.blurRadiusY, g.amountPixelsX, g.amountPixelsY }));
}

EdgeDistort::EdgeDistort(NodePtr node)
    : ImageNode<EdgeDistortOp>(node)
{
}

EdgeDistort::~EdgeDistort()
{
}

void
EdgeDistort::initializeKnobs()
{
    ImageNode<EdgeDistortOp>::initializeKnobs();
    NodePtr node = getNode();
    const KnobLayerSelectPtr maskLayer = op().fillKnobs.edgeMaskLayer.lock();
    if (node && maskLayer) {
        node->declareLayerKnob(maskLayer, -1, LayerKnobSpec::eRoleTarget);
    }
    op().filterKnobs.updateVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
}

bool
EdgeDistort::knobChanged(KnobI* k,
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

    return ImageNode<EdgeDistortOp>::knobChanged(k, reason, view, time, originatedFromMainThread);
}

void
EdgeDistort::onKnobsLoaded()
{
    op().filterKnobs.updateVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
}

void
EdgeDistort::addProducedPlanes(double time,
                               ViewIdx view,
                               std::list<ImageLayerDesc>* planes)
{
    ImageLayerDesc layer;

    if (op().fillKnobs.resolveEdgeMaskLayer(*this, getSourceInput(), time, view, &layer)) {
        planes->push_back(layer);
    }
}

void
EdgeDistort::getRegionsOfInterest(double time,
                                  const RenderScale& scale,
                                  const RectD& outputRoD,
                                  const RectD& renderWindow,
                                  ViewIdx view,
                                  RoIMap* ret)
{
    ImageNode<EdgeDistortOp>::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    const EdgeDistortParams params = op().bake(KnobReader(time, view));
    const PassContext context = getPassContext(time, view, scale);
    const EdgeDistortGeometry g = EdgeDistortOp::geometry(params, context);
    const RectI window = PassExec::toPixelEnclosing(renderWindow, scale, context.pixelAspectRatio);
    const RectD roi = PassExec::toCanonical(passListSourceRoI(window, distortPasses(params.fill, g)), scale, context.pixelAspectRatio);

    std::vector<EffectInstancePtr> inputs;
    if (edgeFillMatteReadsInput(params.fill.matte)) {
        inputs.push_back(getInput(kEdgeDistortInputMatte));
    }
    inputs.push_back(getInput(kEdgeDistortInputVector));
    for (const EffectInstancePtr& input : inputs) {
        if (!input) {
            continue;
        }
        RoIMap::iterator found = ret->find(input);
        if (found != ret->end()) {
            found->second.merge(roi);
        } else {
            (*ret)[input] = roi;
        }
    }
}

bool
EdgeDistort::opPassesInputLayer(int inputNb,
                                const ImageLayerDesc& plane,
                                double time,
                                ViewIdx view,
                                ImageLayerDesc* layer) const
{
    if ((inputNb != kEdgeDistortInputMatte) && (inputNb != kEdgeDistortInputVector)) {
        *layer = plane;

        return true;
    }

    // Resolving only reads knobs and the inputs' layers.
    return const_cast<EdgeDistort*>(this)->resolveInputPlaneForRender(inputNb, time, view, layer, NULL);
}

RectI
EdgeDistort::opPassesInputRoI(int inputNb,
                              double time,
                              ViewIdx view,
                              const RectI& outputRect,
                              const RenderScale& scale) const
{
    if ((inputNb != kEdgeDistortInputMatte) && (inputNb != kEdgeDistortInputVector)) {
        return outputRect;
    }
    const EdgeDistortParams params = op().bake(KnobReader(time, view));
    const EdgeDistortGeometry g = EdgeDistortOp::geometry(params, getPassContext(time, view, scale));

    return passListSourceRoI(outputRect, distortPasses(params.fill, g));
}

StatusEnum
EdgeDistort::renderOp(const RenderActionArgs& args,
                      const StagePlan& plan)
{
    const int sourceInput = plan.sourceInput;
    const EdgeDistortParams params = op().bake(KnobReader(args.time, args.view));
    const PassContext context = getPassContext(args.time, args.view, args.mappedScale);
    const EdgeDistortGeometry geometry = EdgeDistortOp::geometry(params, context);
    RectI domain;
    if (!passScratchRect(*this, plan, distortPasses(params.fill, geometry), args.roi, args.time, args.mappedScale, args.view, &domain)) {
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
    RectI window;
    const bool overlapsDomain = !PassExec::isEmptyRect(domain) && PassExec::intersectRects(args.roi, domain, &window) && !PassExec::isEmptyRect(window);
    const bool needsWarp = fourChannels && (plan.mix != 0.) && overlapsDomain;
    const bool needsMask = !maskPlanes.empty() && overlapsDomain;
    const RectI noExtent(0, 0, 0, 0);
    if (!needsWarp && !needsMask) {
        StatusEnum status = colourArgs.outputLayers.empty() ? eStatusOK : runPassesCpu(*this, plan, colourArgs, distortPasses(params.fill, geometry));
        for (const ImagePtr& dst : maskPlanes) {
            if (status == eStatusOK) {
                status = EdgeFillKit::writeEdgeMaskPlane(dst, args.roi, noExtent, noExtent, nullptr, ImagePtr());
            }
        }

        return status;
    }

    std::array<double, 3> luma;
    EdgeFillKit::workingLuma(getApp(), luma.data());
    RenderCancellation cancel(this);
    const int nThreads = appPTR->getNCPUsAvailableForEffect();

    ImageLayerDesc sourceLayer;
    const bool hasSource = EdgeFillKit::sourceColourLayer(*this, sourceInput, args.time, args.view, &sourceLayer);
    ImagePtr src;
    if (hasSource) {
        RectI sourceRoI;
        // Mapped to the clip's components, as runPassesCpu() reads the source.
        src = getImage(sourceInput, args.time, args.mappedScale, args.view, NULL, &sourceLayer, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &sourceRoI);
    }
    if (src && !PassExec::isFloatImage(src)) {
        return eStatusFailed;
    }
    std::vector<float> source;
    if (!EdgePushFill::readSourcePlanes(src, domain, nThreads, cancel, &source)) {
        return eStatusFailed;
    }
    const std::size_t domainPixels = (std::size_t)domain.width() * (std::size_t)domain.height();
    const float* sourceAlpha = source.data() + (std::size_t)kAlphaPlane * domainPixels;

    const EffectInstancePtr matteInput = getInput(kEdgeDistortInputMatte);
    std::shared_ptr<const EdgeFillMatte> matte;
    if (edgeFillMatteReadsInput(params.fill.matte) && matteInput) {
        ImageLayerDesc layer;
        if (resolveInputPlaneForRender(kEdgeDistortInputMatte, args.time, args.view, &layer, NULL)) {
            RectI roiPixel;
            const ImagePtr image = getImage(kEdgeDistortInputMatte, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roiPixel);
            matte = EdgeFillMatte::fromImage(image, domain);
        }
    }

    StatusEnum status = eStatusOK;
    if (colourArgs.outputLayers.empty()) {
        status = eStatusOK;
    } else if (!needsWarp) {
        status = runPassesCpu(*this, plan, colourArgs, distortPasses(params.fill, geometry));
    } else {
        std::shared_ptr<const EdgeFillMatte> vector;
        if (getInput(kEdgeDistortInputVector)) {
            ImagePtr image;
            ImageLayerDesc layer;
            if (resolveInputPlaneForRender(kEdgeDistortInputVector, args.time, args.view, &layer, NULL)) {
                RectI roiPixel;
                image = getImage(kEdgeDistortInputVector, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roiPixel);
            }
            vector = EdgeFillMatte::fromImage(image, domain);
        }

        std::vector<float> matteValues;
        if (!vector && !EdgeFillKit::computeWeights(displacementMatteParams(params.fill), luma.data(), domain, sourceAlpha, matte.get(), &matteValues, geometry.erodeX, geometry.erodeY, nThreads, cancel)) {
            return eStatusFailed;
        }
        const EdgeDistortWarp::Axis xAxis = EdgeDistortWarp::axis(geometry.sigmaX, geometry.amountX);
        const EdgeDistortWarp::Axis yAxis = EdgeDistortWarp::axis(geometry.sigmaY, geometry.amountY);
        std::vector<float> displacement;
        if (!EdgeDistortWarp::displacement(domain, matteValues.data(), vector.get(), xAxis, yAxis, (float)geometry.aspect, nThreads, cancel, &displacement)) {
            return eStatusFailed;
        }

        std::vector<float> plate(domainPixels * kPlateComps);
        if (!EdgeFillKit::forEachRow(domain.height(), (std::size_t)domain.width(), nThreads, cancel, [&](int row) {
                const std::size_t first = (std::size_t)row * domain.width();
                for (std::size_t i = first; i < first + (std::size_t)domain.width(); ++i) {
                    for (int c = 0; c < kPlateComps; ++c) {
                        plate[i * kPlateComps + c] = straightColour(source[(std::size_t)c * domainPixels + i], sourceAlpha[i], params.fill.sourcePremultiplied);
                    }
                }
            })) {
            return eStatusFailed;
        }

        std::vector<float> warped;
        if (!EdgeDistortWarp::warp(domain, window, plate.data(), displacement, params.filter, params.clamp, nThreads, cancel, &warped)) {
            return eStatusFailed;
        }
        // compositePasses() reads the weights plane then the colour: weights of 0 take the warp
        // whole.
        const std::size_t windowPixels = (std::size_t)window.width() * (std::size_t)window.height();
        std::shared_ptr<std::vector<float>> composite = std::make_shared<std::vector<float>>(windowPixels, 0.f);
        composite->insert(composite->end(), warped.begin(), warped.end());
        status = runPassesCpu(*this, plan, colourArgs, distortPasses(params.fill, geometry, composite, window));
    }

    if (!maskPlanes.empty()) {
        RectI valid = noExtent;
        std::vector<float> solid;
        const bool masks = needsMask && src && PassExec::intersectRects(src->getBounds(), domain, &valid);
        if (!masks) {
            valid = noExtent;
        } else if ((status == eStatusOK) && !EdgeFillKit::computeWeights(params.fill, luma.data(), domain, sourceAlpha, matte.get(), &solid, geometry.erodeX, geometry.erodeY, nThreads, cancel)) {
            return eStatusFailed;
        }
        for (const ImagePtr& dst : maskPlanes) {
            if (status == eStatusOK) {
                status = EdgeFillKit::writeEdgeMaskPlane(dst, args.roi, valid, domain, masks ? solid.data() : nullptr, masks ? src : ImagePtr());
            }
        }
    }

    return status;
} // EdgeDistort::renderOp

NATRON_NAMESPACE_EXIT
