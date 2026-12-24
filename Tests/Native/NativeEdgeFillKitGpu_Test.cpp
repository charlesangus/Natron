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

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "NativeParity.h"
#include "Tests/Native/NativeGpuParity.h"

#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/RectI.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Nodes/Image/GpuRender.h"
#endif

NATRON_NAMESPACE_USING

// EdgeFillKit's GPU stages against the CPU kit: the weights of every `matte` option, with and
// without softness and an erosion of either sign, and the edge mask.

#ifdef NATRON_HAVE_GPU
namespace {

// The window the weights cover, offset from the origin; the source and the Matte cover parts of it
// and reach past it, so that both are read outside their pixels.
const RectI kWindow(-3, 2, 45, 33);
const RectI kSourceBounds(0, 4, 40, 30);
const RectI kMatteBounds(-6, 0, 30, 36);
// The source's rows are padded, so that its stride is not its width.
const int kSourceStrideFloats = (40 + 3) * 4;

const double kLuma[3] = { 0.2722287168, 0.6740817658, 0.0536895174 };

const ParityTolerance kTolerance = ParityTolerance::make(0., 1e-4);

float
clamp01(double v)
{
    return (float)std::min(1., std::max(0., v));
}

// A disc of alpha 1 out to radius 8 around (cx, cy), ramping to 0 at 14, its rim perturbed so that
// the ramp holds many distinct values.
float
discAlpha(int x,
          int y,
          double cx,
          double cy)
{
    const double r = std::sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));

    return clamp01((14. - r) / 6. + 0.05 * std::sin(0.9 * x + 1.3 * y));
}

struct Fixture {
    // RGBA over kSourceBounds, rows kSourceStrideFloats apart.
    std::vector<float> source;
    // RGBA over kMatteBounds.
    std::vector<float> matteRGBA;
    // The source's alpha over kWindow, 0 past the source.
    std::vector<float> windowAlpha;
};

const Fixture&
fixture()
{
    static Fixture f;

    if (!f.source.empty()) {
        return f;
    }
    f.source.assign((std::size_t)kSourceStrideFloats * kSourceBounds.height(), 0.f);
    for (int y = kSourceBounds.y1; y < kSourceBounds.y2; ++y) {
        for (int x = kSourceBounds.x1; x < kSourceBounds.x2; ++x) {
            float* px = f.source.data() + (std::size_t)(y - kSourceBounds.y1) * kSourceStrideFloats + (std::size_t)(x - kSourceBounds.x1) * 4;
            px[0] = clamp01(0.5 + 0.4 * std::sin(0.3 * x));
            px[1] = clamp01(0.5 + 0.4 * std::cos(0.2 * y));
            px[2] = 0.25f;
            px[3] = discAlpha(x, y, 20., 17.);
        }
    }
    f.matteRGBA.assign((std::size_t)kMatteBounds.width() * kMatteBounds.height() * 4, 0.f);
    for (int y = kMatteBounds.y1; y < kMatteBounds.y2; ++y) {
        for (int x = kMatteBounds.x1; x < kMatteBounds.x2; ++x) {
            float* px = f.matteRGBA.data() + ((std::size_t)(y - kMatteBounds.y1) * kMatteBounds.width() + (std::size_t)(x - kMatteBounds.x1)) * 4;
            px[0] = clamp01(0.5 + 0.49 * std::sin(0.37 * x + 0.71 * y));
            px[1] = clamp01(0.5 + 0.49 * std::sin(0.53 * x - 0.29 * y + 1.1));
            px[2] = clamp01(0.5 + 0.49 * std::cos(0.19 * x + 0.43 * y));
            px[3] = discAlpha(x, y, 12., 20.);
        }
    }
    f.windowAlpha.assign((std::size_t)kWindow.width() * kWindow.height(), 0.f);
    for (int y = std::max(kWindow.y1, kSourceBounds.y1); y < std::min(kWindow.y2, kSourceBounds.y2); ++y) {
        for (int x = std::max(kWindow.x1, kSourceBounds.x1); x < std::min(kWindow.x2, kSourceBounds.x2); ++x) {
            f.windowAlpha[(std::size_t)(y - kWindow.y1) * kWindow.width() + (std::size_t)(x - kWindow.x1)] = f.source[(std::size_t)(y - kSourceBounds.y1) * kSourceStrideFloats + (std::size_t)(x - kSourceBounds.x1) * 4 + 3];
        }
    }

    return f;
}

// The Matte's first nComps components, as a Matte image of that many components carries them.
std::vector<float>
matteComponents(int nComps)
{
    const std::vector<float>& rgba = fixture().matteRGBA;
    const std::size_t pixels = rgba.size() / 4;
    std::vector<float> out(pixels * (std::size_t)nComps);

    for (std::size_t i = 0; i < pixels; ++i) {
        for (int c = 0; c < nComps; ++c) {
            // A single component is the Matte's alpha, as an alpha-only image carries it.
            out[i * nComps + c] = (nComps == 1) ? rgba[i * 4 + 3] : rgba[i * 4 + c];
        }
    }

    return out;
}

EdgeFillParams
paramsFor(EdgeFillMatteEnum matte,
          double threshold,
          double softness)
{
    EdgeFillParams params;

    params.matte = matte;
    params.threshold = threshold;
    params.softness = softness;

    return params;
}

// The CPU kit's weights over kWindow; nComps 0 is no Matte, and -1 a connected one with no pixels.
std::vector<float>
cpuWeights(const EdgeFillParams& params,
           int matteComps,
           double erodeX,
           double erodeY)
{
    EdgeFillMatte matte;

    if (matteComps > 0) {
        matte.bounds = kMatteBounds;
        matte.nComps = matteComps;
        matte.pixels = matteComponents(matteComps);
    }
    matte.connected = matteComps != 0;
    std::vector<float> w;
    EdgeFillKit::computeWeights(params, kLuma, kWindow, fixture().windowAlpha.data(), (matteComps != 0) ? &matte : nullptr, &w, erodeX, erodeY);

    return w;
}

std::string
caseName(const EdgeFillParams& params,
         int matteComps,
         double erodeX,
         double erodeY)
{
    std::ostringstream os;

    os << "matte " << (int)params.matte << " with " << matteComps << " components, threshold " << params.threshold << ", softness " << params.softness
       << ", erode " << erodeX << " x " << erodeY;

    return os.str();
}

bool
transfer(gpu::GpuRuntime& runtime,
         gpu::GpuBuffer& buffer,
         void* data,
         std::size_t bytes,
         bool toDevice)
{
    gpu::TimelineValue done;
    const gpu::HostRange range { data, bytes };
    gpu::GpuStatus s = toDevice ? runtime.upload(range, buffer, 0, done) : runtime.download(buffer, 0, range, done);
    if (s) {
        s = runtime.wait(done);
    }
    EXPECT_TRUE(bool(s)) << s.message;

    return bool(s);
}

// Uploads data into the runtime's buffer of slot, or returns null after a failed expectation.
gpu::GpuBuffer*
uploaded(GpuParityRuntime& runtime,
         int slot,
         std::vector<float> data)
{
    gpu::GpuBuffer* buffer = runtime.buffer(slot, data.size());

    if (!buffer || !transfer(runtime.runtime(), *buffer, data.data(), data.size() * sizeof(float), true)) {
        return nullptr;
    }

    return buffer;
}

bool
submit(std::unique_ptr<gpu::GpuRecordContext>& context)
{
    const gpu::GpuStatus submitted = context->submitAndWait();

    EXPECT_TRUE(bool(submitted)) << submitted.message;
    context.reset();

    return bool(submitted);
}

GpuImageView
sourceView(gpu::GpuBuffer* buffer)
{
    GpuImageView view;

    view.buffer = buffer;
    view.bounds = kSourceBounds;
    view.rowStrideFloats = kSourceStrideFloats;
    view.nComps = 4;

    return view;
}

// recordWeightsGpu() over kWindow into out; nComps 0 is no Matte, and -1 a connected one with no
// pixels. False after a failed
// expectation.
bool
gpuWeights(GpuParityRuntime& runtime,
           const EdgeFillParams& params,
           int matteComps,
           double erodeX,
           double erodeY,
           std::vector<float>* out)
{
    const std::size_t pixels = (std::size_t)kWindow.width() * kWindow.height();
    gpu::GpuBuffer* source = uploaded(runtime, 0, fixture().source);
    gpu::GpuBuffer* weights = uploaded(runtime, 2, std::vector<float>(pixels, std::numeric_limits<float>::quiet_NaN()));
    if (!source || !weights) {
        return false;
    }
    GpuImageView matte;
    if (matteComps > 0) {
        matte.buffer = uploaded(runtime, 1, matteComponents(matteComps));
        if (!matte.buffer) {
            return false;
        }
        matte.bounds = kMatteBounds;
        matte.rowStrideFloats = kMatteBounds.width() * matteComps;
        matte.nComps = matteComps;
    }

    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = runtime.runtime().newRecordContext(context);
    EXPECT_TRUE(bool(created)) << created.message;
    if (!created) {
        return false;
    }
    const bool recorded = EdgeFillKit::recordWeightsGpu(*context, params, kLuma, kWindow, sourceView(source), 3, matte, *weights, erodeX, erodeY, matteComps != 0);
    EXPECT_TRUE(recorded);
    if (!recorded || !submit(context)) {
        return false;
    }
    std::vector<float> result(pixels);
    if (!transfer(runtime.runtime(), *weights, result.data(), pixels * sizeof(float), false)) {
        return false;
    }
    out->swap(result);

    return true;
}

void
expectWeightsParity(GpuParityRuntime& runtime,
                    const EdgeFillParams& params,
                    int matteComps,
                    double erodeX,
                    double erodeY)
{
    const std::string name = caseName(params, matteComps, erodeX, erodeY);
    std::vector<float> gpu;

    ASSERT_TRUE(gpuWeights(runtime, params, matteComps, erodeX, erodeY, &gpu)) << name;
    const std::vector<float> cpu = cpuWeights(params, matteComps, erodeX, erodeY);
    ASSERT_EQ(cpu.size(), gpu.size()) << name;
    const ImageDiff diff = compareImages(cpu, gpu, kTolerance);
    EXPECT_GT(diff.compared, 0u) << name;
    EXPECT_EQ(0u, diff.mismatches) << name << ": first at pixel " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
}

struct RampCase {
    double threshold;
    double softness;
};

const RampCase kRamps[] = {
    { 1., 0. },
    { 0.5, 0. },
    { 0.6, 0.3 },
};

struct ErodeCase {
    double x;
    double y;
};

// Whole and fractional radii of both signs, round and elliptical.
const ErodeCase kErodes[] = {
    { 0., 0. },
    { 2.5, 2.5 },
    { -1.7, -1.7 },
    { 3., 1.25 },
    { -0.4, -2. },
};

} // namespace
#endif // NATRON_HAVE_GPU

// Every `matte` option, every component count a Matte may have, with softness 0 and a ramp, and
// eroded and dilated by whole and fractional radii.
TEST(NativeEdgeFillKitGpu, WeightsMatchTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const EdgeFillMatteEnum options[] = {
        eEdgeFillMatteNone,
        eEdgeFillMatteSourceAlpha,
        eEdgeFillMatteSourceInvertedAlpha,
        eEdgeFillMatteLuminance,
        eEdgeFillMatteInvertedLuminance,
        eEdgeFillMatteAlpha,
        eEdgeFillMatteInvertedAlpha,
    };
    for (EdgeFillMatteEnum option : options) {
        std::vector<int> matteComps;
        if (edgeFillMatteReadsInput(option)) {
            matteComps = { 1, 2, 3, 4 };
        } else {
            matteComps = { 0 };
        }
        for (int nComps : matteComps) {
            for (const RampCase& ramp : kRamps) {
                for (const ErodeCase& erode : kErodes) {
                    expectWeightsParity(*runtime, paramsFor(option, ramp.threshold, ramp.softness), nComps, erode.x, erode.y);
                }
            }
        }
    }
#endif
}

// A Matte option with no Matte is an empty matte, nothing solid, eroded or not.
TEST(NativeEdgeFillKitGpu, DisconnectedMatteIsEmpty)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    for (EdgeFillMatteEnum option : { eEdgeFillMatteLuminance, eEdgeFillMatteInvertedLuminance, eEdgeFillMatteAlpha, eEdgeFillMatteInvertedAlpha }) {
        for (const ErodeCase& erode : kErodes) {
            const EdgeFillParams params = paramsFor(option, 0.5, 0.2);
            std::vector<float> gpu;
            ASSERT_TRUE(gpuWeights(*runtime, params, 0, erode.x, erode.y, &gpu));
            const std::size_t solid = (std::size_t)std::count_if(gpu.begin(), gpu.end(), [](float w) { return w != 0.f; });
            EXPECT_EQ(0u, solid) << caseName(params, 0, erode.x, erode.y);
            expectWeightsParity(*runtime, params, 0, erode.x, erode.y);
        }
    }
#endif
}

// A connected Matte with no pixels over the window reads 0 everywhere: nothing is solid, and with
// an inverted option everything is, eroded or not, as on the CPU.
TEST(NativeEdgeFillKitGpu, ConnectedMatteWithNoPixelsReadsZero)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    for (EdgeFillMatteEnum option : { eEdgeFillMatteLuminance, eEdgeFillMatteInvertedLuminance, eEdgeFillMatteAlpha, eEdgeFillMatteInvertedAlpha }) {
        const bool inverted = (option == eEdgeFillMatteInvertedLuminance) || (option == eEdgeFillMatteInvertedAlpha);
        for (const ErodeCase& erode : kErodes) {
            const EdgeFillParams params = paramsFor(option, 0.5, 0.2);
            std::vector<float> gpu;
            ASSERT_TRUE(gpuWeights(*runtime, params, -1, erode.x, erode.y, &gpu));
            const std::size_t solid = (std::size_t)std::count_if(gpu.begin(), gpu.end(), [](float w) { return w != 0.f; });
            if (!inverted) {
                EXPECT_EQ(0u, solid) << caseName(params, -1, erode.x, erode.y);
            } else if (erode.x == 0. && erode.y == 0.) {
                EXPECT_EQ(gpu.size(), solid) << caseName(params, -1, erode.x, erode.y);
            }
            expectWeightsParity(*runtime, params, -1, erode.x, erode.y);
        }
    }
#endif
}

// An erosion past the GPU's radius cap is refused, so that the caller renders on the CPU.
TEST(NativeEdgeFillKitGpu, ErodePastTheCapIsRefused)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    EXPECT_TRUE(EdgeFillKit::canErodeOnGpu(255., -255.));
    EXPECT_FALSE(EdgeFillKit::canErodeOnGpu(255.5, 0.));
    EXPECT_FALSE(EdgeFillKit::canErodeOnGpu(0., -300.));

    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuBuffer* source = uploaded(*runtime, 0, fixture().source);
    gpu::GpuBuffer* weights = runtime->buffer(2, (std::size_t)kWindow.width() * kWindow.height());
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(weights != nullptr);
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = runtime->runtime().newRecordContext(context);
    ASSERT_TRUE(bool(created)) << created.message;
    EXPECT_FALSE(EdgeFillKit::recordWeightsGpu(*context, paramsFor(eEdgeFillMatteSourceAlpha, 1., 0.), kLuma, kWindow, sourceView(source), 3, GpuImageView(), *weights, 300., 300.));
#endif
}

// The edge mask, alpha * (1 - w), into every channel of an output reaching past the window and the
// source, against EdgeFillKit::edgeMaskRow().
TEST(NativeEdgeFillKitGpu, EdgeMaskMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const RectI output(-8, -1, 50, 37);
    const RectI valid(std::max(kWindow.x1, kSourceBounds.x1), std::max(kWindow.y1, kSourceBounds.y1), std::min(kWindow.x2, kSourceBounds.x2), std::min(kWindow.y2, kSourceBounds.y2));
    const std::vector<float> weightsCpu = cpuWeights(paramsFor(eEdgeFillMatteSourceAlpha, 0.6, 0.3), 0, 1.5, 1.5);
    const std::vector<float>& alpha = fixture().windowAlpha;

    for (int nComps : { 1, 4 }) {
        const std::size_t outFloats = (std::size_t)output.width() * output.height() * nComps;
        gpu::GpuBuffer* source = uploaded(*runtime, 0, fixture().source);
        gpu::GpuBuffer* weights = uploaded(*runtime, 2, weightsCpu);
        gpu::GpuBuffer* dst = uploaded(*runtime, 3, std::vector<float>(outFloats, std::numeric_limits<float>::quiet_NaN()));
        ASSERT_TRUE(source != nullptr);
        ASSERT_TRUE(weights != nullptr);
        ASSERT_TRUE(dst != nullptr);
        GpuImageView dstView;
        dstView.buffer = dst;
        dstView.bounds = output;
        dstView.rowStrideFloats = output.width() * nComps;
        dstView.nComps = nComps;

        std::unique_ptr<gpu::GpuRecordContext> context;
        const gpu::GpuStatus created = runtime->runtime().newRecordContext(context);
        ASSERT_TRUE(bool(created)) << created.message;
        ASSERT_TRUE(EdgeFillKit::recordEdgeMaskGpu(*context, kWindow, *weights, sourceView(source), 3, valid, dstView, output));
        ASSERT_TRUE(submit(context));
        std::vector<float> gpu(outFloats);
        ASSERT_TRUE(transfer(runtime->runtime(), *dst, gpu.data(), outFloats * sizeof(float), false));

        std::vector<float> cpu(outFloats, 0.f);
        std::vector<float> mask((std::size_t)valid.width());
        for (int y = valid.y1; y < valid.y2; ++y) {
            const std::size_t row = (std::size_t)(y - kWindow.y1) * kWindow.width() + (std::size_t)(valid.x1 - kWindow.x1);
            EdgeFillKit::edgeMaskRow(alpha.data() + row, weightsCpu.data() + row, valid.width(), mask.data());
            for (int x = valid.x1; x < valid.x2; ++x) {
                for (int c = 0; c < nComps; ++c) {
                    cpu[((std::size_t)(y - output.y1) * output.width() + (std::size_t)(x - output.x1)) * nComps + c] = mask[(std::size_t)(x - valid.x1)];
                }
            }
        }
        const ImageDiff diff = compareImages(cpu, gpu, kTolerance);
        EXPECT_GT(diff.compared, 0u) << nComps << " components";
        EXPECT_EQ(0u, diff.mismatches) << nComps << " components: first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
    }
#endif
}
