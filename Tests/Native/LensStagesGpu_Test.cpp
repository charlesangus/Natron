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
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Tests/Native/NativeGpuParity.h"

#include "Engine/Nodes/Filter/LensStages.h"
#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Nodes/Filter/TracedLens.h"
#include "Engine/Nodes/Filter/TracedStagesGpu.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/ZemaxParser.h"
#include "Engine/RenderScale.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING
using namespace Natron::Optics;
using Natron::LensTrace::LensStageAmounts;
using Natron::LensTrace::LensStages;
using Natron::LensTrace::LensTable;
using Natron::LensTrace::LensTableParams;
using Natron::LensTrace::LensTableQuality;
using Natron::LensTrace::LensVignettingMode;

// lensstages.slang's vignetting against LensStages::illuminationAt(), on a frame the stages only
// darken: the gain per colour channel, with the aperture's tint, is the CPU's within float rounding.

namespace {

const char* const kArchive = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz";
const char* const kGlassJson = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";

const int kWidth = 48;
const int kHeight = 36;
const int kComps = 4;

std::shared_ptr<const LensTable>
doubleGauss(double fNumber,
            bool frontFootprint = false)
{
    static LensDatabase db(kArchive);
    static GlassCatalogue catalogue;
    static const bool loaded = [] {
        std::string error;

        return catalogue.load(kGlassJson, &error);
    }();
    EXPECT_TRUE(loaded);
    Prescription lens;
    std::string error;
    EXPECT_TRUE(db.prescription(std::string(kClassicDesignsVendor) + "/dgauss50", &lens, &error)) << error;
    LensTableParams p;
    p.fNumber = fNumber;
    p.quality = LensTableQuality::Draft;
    p.spotMeshes = frontFootprint;
    p.frontFootprint = frontFootprint;
    std::shared_ptr<const LensTable> table = LensTable::build(lens, catalogue, p, &error);
    EXPECT_TRUE(table != nullptr) << error;

    return table;
}

std::vector<float>
testImage()
{
    std::vector<float> pixels((std::size_t)kWidth * kHeight * kComps);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            for (int c = 0; c < kComps; ++c) {
                pixels[((std::size_t)y * kWidth + x) * kComps + c] = 0.25f + (float)((x * (7 + 2 * c) + y * (3 + c)) % 11) / 10.f;
            }
        }
    }

    return pixels;
}

#ifdef NATRON_HAVE_GPU

bool
transfer(gpu::GpuRuntime& runtime,
         gpu::GpuBuffer& buffer,
         std::vector<float>& data,
         bool toDevice)
{
    gpu::TimelineValue done;
    const gpu::HostRange range { data.data(), data.size() * sizeof(float) };
    gpu::GpuStatus s = toDevice ? runtime.upload(range, buffer, 0, done) : runtime.download(buffer, 0, range, done);
    if (s) {
        s = runtime.wait(done);
    }
    EXPECT_TRUE(bool(s)) << s.message;

    return bool(s);
}

bool
stagesOnGpu(GpuParityRuntime& runtime,
            const LensStages& stages,
            const std::vector<float>& source,
            std::vector<float>* out)
{
    gpu::GpuRuntime& vk = runtime.runtime();
    std::vector<float> input = source;
    std::vector<float> result(source.size(), -1.f);
    gpu::GpuBuffer* src = runtime.buffer(0, source.size());
    gpu::GpuBuffer* dst = runtime.buffer(1, source.size());
    if (!src || !dst || !transfer(vk, *src, input, true) || !transfer(vk, *dst, result, true)) {
        return false;
    }
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    EXPECT_TRUE(bool(created)) << created.message;
    if (!created) {
        return false;
    }
    const RectI rect(0, 0, kWidth, kHeight);
    GpuImageView view;
    view.bounds = rect;
    view.rowStrideFloats = kWidth * kComps;
    view.nComps = kComps;
    PassGpuIO io(*context);
    io.source = view;
    io.source.buffer = src;
    io.sourceValid = rect;
    io.filtered = view;
    io.filtered.buffer = dst;
    io.output = rect;
    io.domain = rect;
    io.rod = rect;
    io.nComps = kComps;
    const TracedStageGeometry geometry(rect, 1., RenderScale());
    const StatusEnum recorded = recordTracedStagesGpu(io, stages, geometry, io.source, rect);
    EXPECT_EQ(eStatusOK, recorded);
    if (recorded != eStatusOK) {
        return false;
    }
    const gpu::GpuStatus submitted = context->submitAndWait();
    EXPECT_TRUE(bool(submitted)) << submitted.message;
    context.reset();
    if (!submitted || !transfer(vk, *dst, result, false)) {
        return false;
    }
    *out = result;

    return true;
}

std::vector<float>
stagesOnCpu(const LensStages& stages,
            const std::vector<float>& source)
{
    const TracedStageGeometry g(RectI(0, 0, kWidth, kHeight), 1., RenderScale());
    std::vector<float> out(source.size());
    for (int y = 0; y < kHeight; ++y) {
        const double fy = ((y + 0.5) / g.scaleY - g.centreY) / g.halfDiagonal;
        for (int x = 0; x < kWidth; ++x) {
            const double fx = ((x + 0.5) / g.scaleX - g.centreX) * g.par / g.halfDiagonal;
            for (int c = 0; c < kComps; ++c) {
                const std::size_t i = ((std::size_t)y * kWidth + x) * kComps + c;
                out[i] = (c < 3) ? source[i] * (float)stages.illuminationAt(fx, fy, c) : source[i];
            }
        }
    }

    return out;
}

void
expectMatchesTheCpu(GpuParityRuntime& runtime,
                    const LensStages& stages,
                    const std::string& what)
{
    const std::vector<float> source = testImage();
    std::vector<float> gpuOut;
    if (!stagesOnGpu(runtime, stages, source, &gpuOut)) {
        return;
    }
    const std::vector<float> cpuOut = stagesOnCpu(stages, source);
    ASSERT_EQ(cpuOut.size(), gpuOut.size()) << what;
    double worst = 0.;
    for (std::size_t i = 0; i < cpuOut.size(); ++i) {
        const double a = cpuOut[i], b = gpuOut[i];
        const double error = std::fabs(a - b) / std::max(1., std::fabs(a));
        worst = std::max(worst, error);
        ASSERT_TRUE(std::isfinite(b)) << what << ": float " << i;
    }
    EXPECT_LE(worst, 1e-5) << what;
}

#endif // NATRON_HAVE_GPU

} // namespace

TEST(LensStagesGpu, AbsoluteVignettingWithAnApertureTintMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const std::shared_ptr<const LensTable> table = doubleGauss(4.);
    ASSERT_TRUE(table != nullptr);
    LensStageAmounts a;
    a.vignetting = 1.;
    a.vignettingMode = LensVignettingMode::Absolute;
    a.vignettingSpread = 0.5;
    expectMatchesTheCpu(*runtime, LensStages(*table, a), "untinted");

    a.apertureTint[0] = 0.4;
    a.apertureTint[1] = 1.;
    a.apertureTint[2] = 1.7;
    const LensStages tinted(*table, a);
    EXPECT_NEAR(0.4, tinted.tintGain(0), 1e-12);
    EXPECT_NEAR(1.7, tinted.tintGain(2), 1e-12);
    expectMatchesTheCpu(*runtime, tinted, "tinted, full vignetting");

    a.vignetting = 0.6;
    const LensStages partial(*table, a);
    EXPECT_NEAR(1. + 0.6 * (0.4 - 1.), partial.tintGain(0), 1e-12);
    expectMatchesTheCpu(*runtime, partial, "tinted, vignetting 0.6");

    a.vignettingMode = LensVignettingMode::Relative;
    const LensStages relative(*table, a);
    EXPECT_EQ(1., relative.tintGain(0));
    expectMatchesTheCpu(*runtime, relative, "relative mode ignores the tint");
#endif
}

// The front filter's shading grid follows the curves in the knot buffer; a filter that darkens to
// one side makes the gain depend on the side of the frame, which the device reads the same.
TEST(LensStagesGpu, FrontFilterShadingMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const std::shared_ptr<const LensTable> table = doubleGauss(2., true);
    ASSERT_TRUE(table != nullptr);
    const int w = 16;
    std::vector<float> ramp((std::size_t)w * w);
    for (int y = 0; y < w; ++y) {
        for (int x = 0; x < w; ++x) {
            ramp[(std::size_t)y * w + x] = 0.1f + 0.9f * (float)x / (w - 1);
        }
    }
    LensStageAmounts a;
    a.vignetting = 0.8;
    a.vignettingMode = LensVignettingMode::Absolute;
    a.vignettingSpread = 0.5;
    a.frontFilter.shape = Natron::BokehFrontFilter::Shape::Image;
    a.frontFilter.parallax = 1.;
    a.frontFilter.imageWidth = w;
    a.frontFilter.imageHeight = w;
    a.frontFilter.image = std::make_shared<const std::vector<float>>(ramp);
    const LensStages absolute(*table, a);
    ASSERT_FALSE(absolute.shadingKnots().empty());
    expectMatchesTheCpu(*runtime, absolute, "absolute, image filter");

    a.vignettingMode = LensVignettingMode::Relative;
    a.frontFilterShading = 0.5;
    a.vignettingSpread = 0.;
    a.coverage = 1.4;
    const LensStages relative(*table, a);
    ASSERT_FALSE(relative.shadingKnots().empty());
    expectMatchesTheCpu(*runtime, relative, "relative, half shading, wide coverage");
#endif
}
