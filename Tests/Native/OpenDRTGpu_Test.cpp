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

#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

#include "Native/NativeGpuParity.h"
#include "NativeParity.h"

#include "Engine/Nodes/Color/OpenDRT.h"

#include "Dctl/OpenDRTParity.h"
#include "Dctl/OpenDRTReference.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

#ifdef NATRON_HAVE_GPU

namespace {
using namespace OpenDRT;
using dctl::float3;
using dctl::make_float3;

// opendrt_test.slang's OpenDrtSampleParams.
struct OpenDrtSampleParams {
    uint32_t count;
    uint32_t mode;
    uint32_t gridWidth;
    uint32_t pad;
};
static_assert(std::is_trivially_copyable<OpenDrtSampleParams>::value, "pushed to the GPU");
static_assert(sizeof(OpenDrtSampleParams) == 16, "must match opendrt_test.slang");
static_assert(sizeof(float3) == 3 * sizeof(float), "samples are uploaded as packed float triples");

constexpr uint32_t kModeList = 0;
constexpr uint32_t kModeGrid = 1;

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

// Renders `input` through opendrt_sample with the baked block packForGpu() writes. In grid mode
// sample i is the pixel (i % gridWidth, i / gridWidth); otherwise every sample is at (0, 0).
bool
deviceRender(GpuParityRuntime& runtime,
             const Baked& baked,
             std::vector<float3> input,
             uint32_t mode,
             uint32_t gridWidth,
             std::vector<float3>& output)
{
    GpuBaked packed = packForGpu(baked);
    const std::size_t floats = input.size() * 3;
    gpu::GpuRuntime& vk = runtime.runtime();
    gpu::GpuBuffer* src = runtime.buffer(0, floats);
    gpu::GpuBuffer* params = runtime.buffer(1, kGpuBakedWords);
    gpu::GpuBuffer* dst = runtime.buffer(2, floats);
    if (!src || !params || !dst) {
        return false;
    }
    if (!transfer(vk, *src, input.data(), floats * sizeof(float), true) || !transfer(vk, *params, &packed, sizeof(packed), true)) {
        return false;
    }
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    EXPECT_TRUE(bool(created)) << created.message;
    if (!created) {
        return false;
    }
    const uint32_t threads = static_cast<uint32_t>(input.size());
    const OpenDrtSampleParams push { threads, mode, gridWidth, 0u };
    const gpu::GpuStatus dispatched = context->dispatch(gpu::GpuKernelId::opendrt_sample, { src, params, dst }, push, { threads, 1u, 1u });
    EXPECT_TRUE(bool(dispatched)) << dispatched.message;
    if (!dispatched) {
        return false;
    }
    const gpu::GpuStatus submitted = context->submitAndWait();
    EXPECT_TRUE(bool(submitted)) << submitted.message;
    if (!submitted) {
        return false;
    }
    output.assign(input.size(), make_float3(0.f, 0.f, 0.f));

    return transfer(vk, *dst, output.data(), floats * sizeof(float), false);
}

// Holds the GPU's code values to the reference's in display light and reports up to five failures.
void
expectDisplayLightMatches(const OpenDRT::Settings& s,
                          const float3& in,
                          const float3& reference,
                          const float3& gpu,
                          OpenDrtErrorStats& stats,
                          const std::string& label)
{
    const float3 want = toDisplayLight(s.displayEotf, reference);
    const float3 got = toDisplayLight(s.displayEotf, gpu);
    const float w[3] = { want.x, want.y, want.z };
    const float g[3] = { got.x, got.y, got.z };
    for (int k = 0; k < 3; ++k) {
        if (!stats.check(openDrtGpuTolerance(s), w[k], g[k]) && stats.failures <= 5) {
            ADD_FAILURE() << label << " in (" << in.x << ", " << in.y << ", " << in.z << ") channel " << k << " reference " << w[k] << " gpu " << g[k];
        }
    }
}

// Renders the samples on the GPU and holds them to the CPU core and, when `preset` is given, to the
// DCTL's preset program.
bool
checkSettings(GpuParityRuntime& runtime,
              const OpenDRT::Settings& s,
              const std::vector<float3>& samples,
              const dctl::DctlProgram* preset,
              OpenDrtErrorStats& cpuStats,
              OpenDrtErrorStats& dctlStats,
              const std::string& label)
{
    const Baked baked = bake(s);
    std::vector<float3> got;
    if (!deviceRender(runtime, baked, samples, kModeList, 1u, got)) {
        ADD_FAILURE() << label << ": the GPU render failed";
        return false;
    }
    for (std::size_t i = 0; i < samples.size(); ++i) {
        expectDisplayLightMatches(s, samples[i], renderOpenDrt(baked, samples[i]), got[i], cpuStats, label + " against the CPU");
        if (preset) {
            expectDisplayLightMatches(s, samples[i], preset->evaluate(samples[i]), got[i], dctlStats, label + " against the DCTL");
        }
    }

    return true;
}

void
setPresetProgram(const dctl::DctlProgram& p,
                 const OpenDRT::Settings& s,
                 int look,
                 int tonescale,
                 int encoding)
{
    p.set("in_gamut", static_cast<int>(s.inputGamut));
    p.set("in_oetf", static_cast<int>(s.inputTransferFunction));
    p.set("tn_Lp", s.displayPeakLuminance);
    p.set("look_preset", look);
    p.set("tonescale_preset", tonescale);
    p.set("_cwp", 0);
    p.set("display_encoding_preset", encoding);
}

void
reportWorst(const char* what,
            const OpenDrtErrorStats& stats)
{
    std::cout << "[ measured ] " << what << ": worst absolute " << stats.worstAbsolute << ", worst relative " << stats.worstRelative << std::endl;
}

} // namespace

// Every look at every display encoding, against the CPU core and the DCTL's preset mode.
TEST(OpenDRTGpu, LooksAndEncodingsMatchCpuAndDctl)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const dctl::DctlProgram& preset = dctl::openDrtProgram();
    OpenDrtResetOnExit reset(preset);
    const std::vector<float3> samples = dctl::openDrtSamples();
    OpenDrtErrorStats cpuStats;
    OpenDrtErrorStats dctlStats;
    for (int look = 0; look < kLookPresetCount; ++look) {
        for (int enc = 0; enc < kDisplayEncodingPresetCount; ++enc) {
            OpenDRT::Settings s;
            applyLook(s, static_cast<LookPreset>(look));
            applyDisplayEncoding(s, static_cast<DisplayEncodingPreset>(enc));
            setPresetProgram(preset, s, look, 0, enc);
            const std::string label = std::string(lookPresetLabel(static_cast<LookPreset>(look))) + " / " + displayEncodingPresetLabel(static_cast<DisplayEncodingPreset>(enc));
            ASSERT_TRUE(checkSettings(*runtime, s, samples, &preset, cpuStats, dctlStats, label));
        }
    }
    reportWorst("looks x encodings against the CPU", cpuStats);
    reportWorst("looks x encodings against the DCTL", dctlStats);
    EXPECT_EQ(0, cpuStats.failures);
    EXPECT_EQ(0, dctlStats.failures);
}

// Every tonescale preset over the Standard look, against the CPU core and the DCTL's preset mode.
TEST(OpenDRTGpu, TonescalePresetsMatchCpuAndDctl)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const dctl::DctlProgram& preset = dctl::openDrtProgram();
    OpenDrtResetOnExit reset(preset);
    const std::vector<float3> samples = dctl::openDrtSamples();
    OpenDrtErrorStats cpuStats;
    OpenDrtErrorStats dctlStats;
    const int look = static_cast<int>(LookPreset::Standard);
    const int enc = static_cast<int>(DisplayEncodingPreset::Rec1886);
    for (int ts = 0; ts < kTonescalePresetCount; ++ts) {
        OpenDRT::Settings s;
        applyLook(s, LookPreset::Standard);
        applyTonescale(s, static_cast<TonescalePreset>(ts));
        applyDisplayEncoding(s, DisplayEncodingPreset::Rec1886);
        // The preset program counts its tonescales from 1; 0 keeps the look's own.
        setPresetProgram(preset, s, look, ts + 1, enc);
        ASSERT_TRUE(checkSettings(*runtime, s, samples, &preset, cpuStats, dctlStats, tonescalePresetLabel(static_cast<TonescalePreset>(ts))));
    }
    reportWorst("tonescale presets against the CPU", cpuStats);
    reportWorst("tonescale presets against the DCTL", dctlStats);
    EXPECT_EQ(0, cpuStats.failures);
    EXPECT_EQ(0, dctlStats.failures);
}

// Every input gamut with every input transfer function against the CPU core. The extra codes straddle
// Arri LogC4's linear segment, which the DCTL enters at the linear-domain break point.
TEST(OpenDRTGpu, InputGamutsAndTransfersMatchCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    std::vector<float3> samples = dctl::openDrtSamples();
    for (float code : { -1.0f, -0.9f, -0.7775f, -0.7774f, -0.5f, -0.1f, 0.0f, 0.05f, 0.0928f, 0.0929f, 0.15f, 0.3f }) {
        samples.push_back(make_float3(code, code, code));
        samples.push_back(make_float3(code, 0.4f, 0.2f));
    }
    OpenDrtErrorStats stats;
    OpenDrtErrorStats unused;
    for (int g = 0; g < kInputGamutCount; ++g) {
        for (int t = 0; t < kInputTransferCount; ++t) {
            OpenDRT::Settings s;
            s.inputGamut = static_cast<InputGamut>(g);
            s.inputTransferFunction = static_cast<InputTransfer>(t);
            ASSERT_TRUE(checkSettings(*runtime, s, samples, nullptr, stats, unused, "input gamut " + std::to_string(g) + " transfer " + std::to_string(t)));
        }
    }
    reportWorst("input gamuts x transfers against the CPU", stats);
    EXPECT_EQ(0, stats.failures);
}

// The module switches the presets never turn off: Purity Compress High off leaves the purity factor
// at 1, and clamp off lets the render leave the display range.
TEST(OpenDRTGpu, PurityCompressHighOffAndClampOffMatchCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const std::vector<float3> samples = dctl::openDrtSamples();
    OpenDrtErrorStats stats;
    OpenDrtErrorStats unused;
    for (int enc = 0; enc < kDisplayEncodingPresetCount; ++enc) {
        for (int variant = 0; variant < 3; ++variant) {
            OpenDRT::Settings s;
            applyDisplayEncoding(s, static_cast<DisplayEncodingPreset>(enc));
            s.enablePurityCompressHigh = variant != 0;
            s.clamp = variant != 1;
            if (variant == 2) {
                s = withoutOptionalModules(s);
                s.clamp = false;
            }
            const std::string label = std::string(displayEncodingPresetLabel(static_cast<DisplayEncodingPreset>(enc))) + (variant == 0 ? " purity compress high off" : variant == 1 ? " clamp off"
                                                                                                                                                                                    : " optional modules and clamp off");
            ASSERT_TRUE(checkSettings(*runtime, s, samples, nullptr, stats, unused, label));
        }
    }
    reportWorst("module switches against the CPU", stats);
    EXPECT_EQ(0, stats.failures);
}

// The tonescale overlay over a whole frame, at full and half render scale, against the CPU core.
TEST(OpenDRTGpu, OverlayGridMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const int width = 64;
    const int height = 36;
    const float3 inputs[] = {
        make_float3(0.0f, 0.0f, 0.0f),
        make_float3(0.18f, 0.18f, 0.18f),
        make_float3(0.6f, 0.12f, 0.03f),
        make_float3(4.0f, 6.0f, 9.0f),
    };
    OpenDrtErrorStats stats;
    for (LookPreset look : { LookPreset::Standard, LookPreset::Umbra }) {
        for (int eotf = 0; eotf < kDisplayEotfCount; ++eotf) {
            for (double scale : { 1.0, 0.5 }) {
                OpenDRT::Settings s;
                applyLook(s, look);
                s.displayEotf = static_cast<DisplayEotf>(eotf);
                if (s.displayEotf == DisplayEotf::PQ || s.displayEotf == DisplayEotf::HLG) {
                    s.displayPeakLuminance = 1000.0f;
                }
                s.tonescaleOverlay = true;
                Frame frame;
                frame.width = width;
                frame.height = height;
                frame.renderScale = scale;
                const Baked baked = bake(s, frame);
                const int w = static_cast<int>(width * scale);
                const int h = static_cast<int>(height * scale);
                for (const float3& in : inputs) {
                    std::vector<float3> got;
                    ASSERT_TRUE(deviceRender(*runtime, baked, std::vector<float3>(w * h, in), kModeGrid, static_cast<uint32_t>(w), got));
                    for (int y = 0; y < h; ++y) {
                        for (int x = 0; x < w; ++x) {
                            float rgb[3] = { in.x, in.y, in.z };
                            render(baked, rgb, x, y);
                            const std::string label = std::string(lookPresetLabel(look)) + " eotf " + std::to_string(eotf) + " scale " + std::to_string(scale) + " at (" + std::to_string(x) + ", " + std::to_string(y) + ")";
                            expectDisplayLightMatches(s, in, make_float3(rgb[0], rgb[1], rgb[2]), got[y * w + x], stats, label);
                        }
                    }
                }
            }
        }
    }
    reportWorst("overlay grid against the CPU", stats);
    EXPECT_EQ(0, stats.failures);
}

#else // NATRON_HAVE_GPU

TEST(OpenDRTGpu, LooksAndEncodingsMatchCpuAndDctl)
{
    reportNoGpu("built without GPU support");
}

TEST(OpenDRTGpu, TonescalePresetsMatchCpuAndDctl)
{
    reportNoGpu("built without GPU support");
}

TEST(OpenDRTGpu, InputGamutsAndTransfersMatchCpu)
{
    reportNoGpu("built without GPU support");
}

TEST(OpenDRTGpu, PurityCompressHighOffAndClampOffMatchCpu)
{
    reportNoGpu("built without GPU support");
}

TEST(OpenDRTGpu, OverlayGridMatchesCpu)
{
    reportNoGpu("built without GPU support");
}

#endif // NATRON_HAVE_GPU
