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

#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

#include "Native/NativeGpuParity.h"
#include "NativeParity.h"

#include "Engine/Nodes/Color/CameraColour.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

#ifdef NATRON_HAVE_GPU

namespace {

// cameracolour_test.slang's CameraColourSampleParams.
struct CameraColourSampleParams {
    uint32_t curve;
    uint32_t mode;
    uint32_t count;
    float m[9];
};
static_assert(std::is_trivially_copyable<CameraColourSampleParams>::value, "pushed to the GPU");
static_assert(sizeof(CameraColourSampleParams) == 48, "must match cameracolour_test.slang");

constexpr uint32_t kModeEncode = 0;
constexpr uint32_t kModeDecode = 1;
constexpr uint32_t kModeMatrix = 2;
constexpr uint32_t kModeDisplay = 3;

// The GPU's log2, exp2 and pow are within a few ulp rather than correctly rounded, and log10 and
// exp10 are composed from them. A device may flush subnormals.
const ParityTolerance kCurveGpuTolerance = ParityTolerance::transcendental().flushing();
// Products and sums are correctly rounded on both sides, in the same order and unfused.
const ParityTolerance kMatrixGpuTolerance = ParityTolerance::exact().flushing();
// PQ is ill-conditioned in float: (c1 + c2 v) / (1 + c3 v) is raised to the 78.84th power, so one
// ulp of v = x^0.1593 from the GPU's pow moves the numerator and denominator by an ulp each and the
// result by up to 1.8e-5. Worst measured on lavapipe: 1.7e-5.
const ParityTolerance kPqGpuTolerance = ParityTolerance::make(0., 3e-5).flushing();

// Display-light triples: greys log-spaced from 1e-7 to 1.6, random colours at log-spaced levels up
// to 1.6, negatives in one channel, and black.
std::vector<float>
displaySamples()
{
    std::vector<float> out;
    for (int i = 0; i <= 400; ++i) {
        const float v = std::pow(10.f, -7.f + 7.2f * i / 400.f);
        out.insert(out.end(), { v, v, v });
    }
    std::mt19937 rng(0x0D7C0103u);
    std::uniform_real_distribution<float> unit(0.f, 1.f);
    for (int i = 0; i < 4096; ++i) {
        const float level = std::pow(10.f, -6.f + 6.2f * unit(rng));
        for (int k = 0; k < 3; ++k) {
            out.push_back(unit(rng) * level);
        }
    }
    for (int i = 1; i <= 30; ++i) {
        out.insert(out.end(), { -0.01f * i, 0.2f, -0.f });
    }
    out.insert(out.end(), { 0.f, 0.f, 0.f });

    return out;
}

// Linear values: zero, small negatives, and magnitudes log-spaced from 1e-7 to the half-float
// maximum, which reach every branch of every encoder.
std::vector<float>
linearSamples()
{
    std::vector<float> out;
    out.push_back(0.f);
    out.push_back(-0.f);
    for (int i = 0; i <= 400; ++i) {
        out.push_back(std::pow(10.f, -7.f + (std::log10(65504.f) + 7.f) * i / 400.f));
    }
    for (int i = 1; i <= 100; ++i) {
        out.push_back(-0.1f * i / 100.f);
    }

    return out;
}

// Code values from -0.1 to 1.2 in even steps, which reach every branch of every decoder.
std::vector<float>
codeSamples()
{
    std::vector<float> out;
    for (int i = 0; i <= 1300; ++i) {
        out.push_back(-0.1f + 1.3f * i / 1300.f);
    }

    return out;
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

// Uploads `input`, dispatches cameracolour_sample over `threads` threads and downloads as many
// floats as were uploaded.
bool
deviceRun(GpuParityRuntime& runtime,
          std::vector<float> input,
          const CameraColourSampleParams& params,
          uint32_t threads,
          std::vector<float>& output)
{
    gpu::GpuRuntime& vk = runtime.runtime();
    gpu::GpuBuffer* src = runtime.buffer(0, input.size());
    gpu::GpuBuffer* dst = runtime.buffer(1, input.size());
    if (!src || !dst) {
        return false;
    }
    if (!transfer(vk, *src, input.data(), input.size() * sizeof(float), true)) {
        return false;
    }
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    EXPECT_TRUE(bool(created)) << created.message;
    if (!created) {
        return false;
    }
    CameraColourSampleParams push = params;
    push.count = threads;
    const gpu::GpuStatus dispatched = context->dispatch(gpu::GpuKernelId::cameracolour_sample, { src, dst }, push, { threads, 1u, 1u });
    EXPECT_TRUE(bool(dispatched)) << dispatched.message;
    if (!dispatched) {
        return false;
    }
    const gpu::GpuStatus submitted = context->submitAndWait();
    EXPECT_TRUE(bool(submitted)) << submitted.message;
    if (!submitted) {
        return false;
    }
    output.assign(input.size(), 0.f);

    return transfer(vk, *dst, output.data(), output.size() * sizeof(float), false);
}

} // namespace

// Every curve both ways against the C++ library: encoders over linear values, decoders over code
// values, out-of-domain inputs giving NaN on both sides.
TEST(CameraColourGpu, CurvesMatchCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const std::vector<float> linear = linearSamples();
    const std::vector<float> codes = codeSamples();

    for (int c = 0; c < CameraColour::kCurveCount; ++c) {
        const CameraColour::Curve curve = static_cast<CameraColour::Curve>(c);
        for (int decode = 0; decode < 2; ++decode) {
            const std::vector<float>& input = decode ? codes : linear;
            const CameraColour::CurveFn fn = decode ? CameraColour::decoder(curve) : CameraColour::encoder(curve);
            const std::string label = std::string(CameraColour::curveInfo(curve).id) + (decode ? " decode" : " encode");
            CameraColourSampleParams params;
            std::memset(&params, 0, sizeof(params));
            params.curve = static_cast<uint32_t>(c);
            params.mode = decode ? kModeDecode : kModeEncode;
            std::vector<float> got;
            ASSERT_TRUE(deviceRun(*runtime, input, params, (uint32_t)input.size(), got)) << label;
            std::size_t mismatches = 0;
            for (std::size_t i = 0; i < input.size(); ++i) {
                const float want = fn(input[i]);
                if (!kCurveGpuTolerance.accepts(want, got[i])) {
                    if (mismatches < 5) {
                        ADD_FAILURE() << label << " of " << input[i] << ": cpu " << want << " gpu " << got[i];
                    }
                    ++mismatches;
                }
            }
            EXPECT_EQ(0u, mismatches) << label;
        }
    }
}

// The display encodings against CameraColour::encodeDisplay(): each power the OpenDRT display EOTFs
// use, PQ and HLG. Negative values pass through the power and PQ encodings and give NaN under HLG
// on both sides.
TEST(CameraColourGpu, DisplayEncodingsMatchCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const std::vector<float> input = displaySamples();
    const std::size_t triples = input.size() / 3;

    const struct {
        CameraColour::DisplayEncoding encoding;
        float power;
        const char* label;
        const ParityTolerance& tolerance;
    } cases[] = {
        { CameraColour::DisplayEncoding::Power, 2.2f, "power 2.2", kCurveGpuTolerance },
        { CameraColour::DisplayEncoding::Power, 2.4f, "power 2.4", kCurveGpuTolerance },
        { CameraColour::DisplayEncoding::Power, 2.6f, "power 2.6", kCurveGpuTolerance },
        { CameraColour::DisplayEncoding::PQ, 2.4f, "PQ", kPqGpuTolerance },
        { CameraColour::DisplayEncoding::HLG, 2.4f, "HLG", kCurveGpuTolerance },
    };
    for (const auto& c : cases) {
        CameraColourSampleParams params;
        std::memset(&params, 0, sizeof(params));
        params.curve = static_cast<uint32_t>(c.encoding);
        params.mode = kModeDisplay;
        params.m[0] = c.power;
        std::vector<float> got;
        ASSERT_TRUE(deviceRun(*runtime, input, params, (uint32_t)triples, got)) << c.label;
        std::size_t mismatches = 0;
        for (std::size_t t = 0; t < triples; ++t) {
            float want[3] = { input[t * 3], input[t * 3 + 1], input[t * 3 + 2] };
            CameraColour::encodeDisplay(c.encoding, want, c.power);
            for (int k = 0; k < 3; ++k) {
                if (!c.tolerance.accepts(want[k], got[t * 3 + k])) {
                    if (mismatches < 5) {
                        ADD_FAILURE() << c.label << " of (" << input[t * 3] << ", " << input[t * 3 + 1] << ", " << input[t * 3 + 2] << ") channel " << k << ": cpu " << want[k] << " gpu " << got[t * 3 + k];
                    }
                    ++mismatches;
                }
            }
        }
        EXPECT_EQ(0u, mismatches) << c.label;
    }
}

// The 3x3 apply against CameraColour::applyMatrix() on random triples, for a few library
// matrices.
TEST(CameraColourGpu, MatrixMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    std::mt19937 rng(0x0D7C0102u);
    std::uniform_real_distribution<float> dist(-2.f, 8.f);
    const std::size_t triples = 1024;
    std::vector<float> input(triples * 3);
    for (float& v : input) {
        v = dist(rng);
    }

    const struct {
        CameraColour::Gamut in;
        CameraColour::Gamut out;
        CameraColour::Adaptation adaptation;
    } cases[] = {
        { CameraColour::Gamut::ACES2065_1, CameraColour::Gamut::Rec709, CameraColour::Adaptation::CAT02 },
        { CameraColour::Gamut::ArriWideGamut4, CameraColour::Gamut::ACEScg, CameraColour::Adaptation::Bradford },
        { CameraColour::Gamut::XYZ, CameraColour::Gamut::P3DCI, CameraColour::Adaptation::None },
    };
    for (const auto& c : cases) {
        const std::string label = std::string(CameraColour::gamutInfo(c.in).id) + " -> " + CameraColour::gamutInfo(c.out).id;
        const CameraColour::Mat3f m = CameraColour::toFloat(CameraColour::gamutConvertMatrix(c.in, c.out, c.adaptation, false));
        CameraColourSampleParams params;
        std::memset(&params, 0, sizeof(params));
        params.mode = kModeMatrix;
        for (int r = 0; r < 3; ++r) {
            for (int k = 0; k < 3; ++k) {
                params.m[r * 3 + k] = m[r][k];
            }
        }
        std::vector<float> got;
        ASSERT_TRUE(deviceRun(*runtime, input, params, (uint32_t)triples, got)) << label;
        std::size_t mismatches = 0;
        for (std::size_t t = 0; t < triples; ++t) {
            float want[3] = { input[t * 3], input[t * 3 + 1], input[t * 3 + 2] };
            CameraColour::applyMatrix(m, want);
            for (int k = 0; k < 3; ++k) {
                if (!kMatrixGpuTolerance.accepts(want[k], got[t * 3 + k])) {
                    if (mismatches < 5) {
                        ADD_FAILURE() << label << " triple " << t << " channel " << k << ": cpu " << want[k] << " gpu " << got[t * 3 + k];
                    }
                    ++mismatches;
                }
            }
        }
        EXPECT_EQ(0u, mismatches) << label;
    }
}

#else // NATRON_HAVE_GPU

TEST(CameraColourGpu, CurvesMatchCpu)
{
    reportNoGpu("built without GPU support");
}

TEST(CameraColourGpu, MatrixMatchesCpu)
{
    reportNoGpu("built without GPU support");
}

TEST(CameraColourGpu, DisplayEncodingsMatchCpu)
{
    reportNoGpu("built without GPU support");
}

#endif // NATRON_HAVE_GPU
