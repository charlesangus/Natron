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
#include <bitset>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "Tests/BaseTest.h"
#include "Tests/Dctl/OpenDRTParity.h"
#include "Tests/Native/NativeGpuParity.h"
#include "Tests/NativeParity.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/ODTOpenDRT.h"
#include "Engine/Nodes/Color/OpenDRT.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Project.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

#ifdef NATRON_HAVE_GPU

namespace {

const double kTime = 1.;
const float kAlpha = 0.625f;

// The node's preset picks. A negative tonescale keeps the look's own.
struct PresetCase {
    int look;
    int tonescale;
    int encoding;
    bool overlay;
};

std::string
presetLabel(const PresetCase& c)
{
    std::string label = std::string(OpenDRT::lookPresetLabel(static_cast<OpenDRT::LookPreset>(c.look))) + " / " + OpenDRT::displayEncodingPresetLabel(static_cast<OpenDRT::DisplayEncodingPreset>(c.encoding));
    if (c.tonescale >= 0) {
        label += std::string(" / ") + OpenDRT::tonescalePresetLabel(static_cast<OpenDRT::TonescalePreset>(c.tonescale));
    }

    return c.overlay ? "overlay " + label : label;
}

// Sets a preset menu so that the pick applies even when the menu already shows the entry.
bool
pickPreset(const NodePtr& node,
           const char* name,
           int index)
{
    KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
    EXPECT_TRUE(bool(knob)) << name;
    if (!knob) {
        return false;
    }
    if (knob->getValue() == index) {
        const int count = static_cast<int>(knob->getEntries_mt_safe().size());
        knob->setValue((index + 1) % count);
    }
    knob->setValue(index);

    return knob->getValue() == index;
}

bool
applyPresets(const NodePtr& node,
             const PresetCase& c)
{
    bool ok = pickPreset(node, kODTOpenDRTParamLookPreset, c.look);
    if (c.tonescale >= 0) {
        ok = ok && pickPreset(node, kODTOpenDRTParamTonescalePreset, c.tonescale);
    }
    ok = ok && pickPreset(node, kODTOpenDRTParamDisplayEncodingPreset, c.encoding);
    ok = ok && setKnobValues(node, kODTOpenDRTParamInputGamut, std::vector<double>(1, static_cast<int>(OpenDRT::InputGamut::FilmlightEGamut)));
    ok = ok && setKnobValues(node, kODTOpenDRTParamInputTransferFunction, std::vector<double>(1, static_cast<int>(OpenDRT::InputTransfer::Linear)));
    ok = ok && setKnobValues(node, kODTOpenDRTParamTonescaleOverlay, std::vector<double>(1, c.overlay ? 1. : 0.));

    return ok;
}

// The shipped DCTL driven by the same preset picks, with the peak luminance the encoding preset
// wrote into the node.
void
setReference(const dctl::DctlProgram& p,
             const PresetCase& c,
             const OpenDRT::Settings& s,
             bool overlay)
{
    p.reset();
    p.set("in_gamut", static_cast<int>(s.inputGamut));
    p.set("in_oetf", static_cast<int>(s.inputTransferFunction));
    p.set("tn_Lp", s.displayPeakLuminance);
    p.set("crv_enable", overlay ? 1 : 0);
    p.set("look_preset", c.look);
    p.set("tonescale_preset", c.tonescale + 1);
    p.set("_cwp", 0);
    p.set("display_encoding_preset", c.encoding);
}

GpuQuery
rgbaQuery(const RenderScale& scale)
{
    GpuQuery query;

    query.time = kTime;
    query.view = ViewIdx(0);
    query.mappedScale = scale;
    query.nComps = 4;
    for (int i = 0; i < 4; ++i) {
        query.processChannels[i] = true;
    }

    return query;
}

// The node's CPU row over every row of an RGBA image covering bounds.
std::vector<float>
cpuRows(const ODTOpenDRT& effect,
        const ODTOpenDRTOp::Params& params,
        const RenderScale& scale,
        const RectI& bounds,
        const std::vector<float>& src)
{
    const int width = bounds.width();
    std::vector<float> dst(src);
    PassContext context;

    context.scale = scale;
    for (int y = bounds.y1; y < bounds.y2; ++y) {
        const std::size_t offset = (std::size_t)(y - bounds.y1) * width * 4;
        RowIO io;
        io.nSrc = 1;
        io.src[0] = src.data() + offset;
        io.dst = dst.data() + offset;
        io.x0 = bounds.x1;
        io.y = y;
        io.width = width;
        io.nComps = 4;
        io.channels = std::bitset<4>(0xF);
        effect.openDrtRow(params, context, io);
    }

    return dst;
}

// Holds one GPU pixel to a reference in display light, reporting up to five failures.
void
expectPixelMatches(const OpenDRT::Settings& s,
                   const dctl::float3& reference,
                   const float* gpu,
                   OpenDrtErrorStats& stats,
                   const std::string& label)
{
    const dctl::float3 want = toDisplayLight(s.displayEotf, reference);
    const dctl::float3 got = toDisplayLight(s.displayEotf, dctl::make_float3(gpu[0], gpu[1], gpu[2]));
    const float w[3] = { want.x, want.y, want.z };
    const float g[3] = { got.x, got.y, got.z };
    for (int k = 0; k < 3; ++k) {
        if (!stats.check(openDrtGpuTolerance(s), w[k], g[k]) && (stats.failures <= 5)) {
            ADD_FAILURE() << label << " channel " << k << " reference " << w[k] << " gpu " << g[k];
        }
    }
}

std::string
pixelLabel(const std::string& label,
           const dctl::float3& in,
           int x,
           int y)
{
    return label + " in (" + std::to_string(in.x) + ", " + std::to_string(in.y) + ", " + std::to_string(in.z) + ") at (" + std::to_string(x) + ", " + std::to_string(y) + ")";
}

void
reportWorst(const char* what,
            const OpenDrtErrorStats& stats)
{
    std::cout << "[ measured ] " << what << ": worst absolute " << stats.worstAbsolute << ", worst relative " << stats.worstRelative << std::endl;
}

} // namespace

class NativeODTOpenDRTGpuTest
    : public BaseTest {
protected:
    NodePtr makeNode()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTOPENDRT), PLUGIN_MAJOR_NATRON_ODTOPENDRT);
        EXPECT_TRUE(bool(node));

        return node;
    }

    // The samples as one RGBA image away from the origin, rendered by the node on the GPU and held
    // to its CPU row and to the DCTL's preset mode.
    void expectSamplesMatch(GpuParityRuntime& runtime,
                            const NodePtr& node,
                            const PresetCase& c,
                            OpenDrtErrorStats& cpuStats,
                            OpenDrtErrorStats& dctlStats)
    {
        const std::string label = presetLabel(c);
        ASSERT_TRUE(applyPresets(node, c)) << label;
        ODTOpenDRT* effect = dynamic_cast<ODTOpenDRT*>(node->getEffectInstance().get());
        ASSERT_TRUE(effect != NULL);
        const OpenDRT::Settings s = effect->settingsAt(kTime, ViewIdx(0));
        const ODTOpenDRTOp::Params params = effect->bakeOpenDRT(kTime, ViewIdx(0));

        const std::vector<dctl::float3> samples = dctl::openDrtSamples();
        const int width = 16;
        const int height = ((int)samples.size() + width - 1) / width;
        const RectI bounds(7, 3, 7 + width, 3 + height);
        GpuParityImage image;
        image.bounds = bounds;
        image.nComps = 4;
        image.pixels.assign((std::size_t)width * height * 4, 0.f);
        for (std::size_t i = 0; i < samples.size(); ++i) {
            image.pixels[i * 4] = samples[i].x;
            image.pixels[i * 4 + 1] = samples[i].y;
            image.pixels[i * 4 + 2] = samples[i].z;
            image.pixels[i * 4 + 3] = kAlpha;
        }
        const GpuQuery query = rgbaQuery(RenderScale::identity);
        ASSERT_TRUE(effect->canRenderOnGpu(query)) << label;
        const GpuRunResult run = runRenderGpu(runtime, *effect, query, std::vector<GpuParityImage>(1, image), nullptr, bounds);
        ASSERT_TRUE(run.ok) << label;
        EXPECT_EQ(0u, run.writtenOutside) << label;
        ASSERT_EQ(image.pixels.size(), run.pixels.size()) << label;
        const std::vector<float> cpu = cpuRows(*effect, params, RenderScale::identity, bounds, image.pixels);

        const dctl::DctlProgram& preset = dctl::openDrtProgram();
        OpenDrtResetOnExit reset(preset);
        setReference(preset, c, s, false);
        for (std::size_t i = 0; i < samples.size(); ++i) {
            const float* gpu = &run.pixels[i * 4];
            const std::string at = pixelLabel(label, samples[i], bounds.x1 + (int)i % width, bounds.y1 + (int)i / width);
            EXPECT_EQ(kAlpha, gpu[3]) << at;
            expectPixelMatches(s, dctl::make_float3(cpu[i * 4], cpu[i * 4 + 1], cpu[i * 4 + 2]), gpu, cpuStats, at + " against the CPU");
            expectPixelMatches(s, preset.evaluate(samples[i]), gpu, dctlStats, at + " against the DCTL");
        }
    }
};

// Every look at every display encoding, against the node's CPU row and the DCTL's preset mode.
TEST_F(NativeODTOpenDRTGpuTest, LooksAndEncodingsMatchCpuAndDctl)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    NodePtr node = makeNode();
    ASSERT_TRUE(bool(node));
    OpenDrtErrorStats cpuStats;
    OpenDrtErrorStats dctlStats;
    for (int look = 0; look < OpenDRT::kLookPresetCount; ++look) {
        for (int enc = 0; enc < OpenDRT::kDisplayEncodingPresetCount; ++enc) {
            const PresetCase c = { look, -1, enc, false };
            expectSamplesMatch(*runtime, node, c, cpuStats, dctlStats);
        }
    }
    reportWorst("looks x encodings against the CPU", cpuStats);
    reportWorst("looks x encodings against the DCTL", dctlStats);
    EXPECT_EQ(0, cpuStats.failures);
    EXPECT_EQ(0, dctlStats.failures);
}

// Every tonescale preset over the Standard look at Rec.1886, against the node's CPU row and the
// DCTL's preset mode.
TEST_F(NativeODTOpenDRTGpuTest, TonescalePresetsMatchCpuAndDctl)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    NodePtr node = makeNode();
    ASSERT_TRUE(bool(node));
    OpenDrtErrorStats cpuStats;
    OpenDrtErrorStats dctlStats;
    for (int ts = 0; ts < OpenDRT::kTonescalePresetCount; ++ts) {
        const PresetCase c = { static_cast<int>(OpenDRT::LookPreset::Standard), ts, static_cast<int>(OpenDRT::DisplayEncodingPreset::Rec1886), false };
        expectSamplesMatch(*runtime, node, c, cpuStats, dctlStats);
    }
    reportWorst("tonescale presets against the CPU", cpuStats);
    reportWorst("tonescale presets against the DCTL", dctlStats);
    EXPECT_EQ(0, cpuStats.failures);
    EXPECT_EQ(0, dctlStats.failures);
}

// The overlay over a format whose origin is not at zero, rendered tile by tile at full and half
// render scale: each tile's pixels are placed in format coordinates as the CPU row places them,
// and at full scale as the DCTL draws them. Under PQ the GPU's rounding in the curve's value moves
// the line's edge pixels by an amount that grows with the frame height, so the format is kept
// small enough for the GPU overlay tolerance.
TEST_F(NativeODTOpenDRTGpuTest, OverlayMatchesCpuAndDctlAtTiledRoi)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const int formatX1 = 10;
    const int formatY1 = 20;
    const int formatWidth = 200;
    const int formatHeight = 100;
    ProjectPtr project = getApp()->getProject();
    project->setAutoSetProjectFormatEnabled(false);
    project->setOrAddProjectFormat(Format(formatX1, formatY1, formatX1 + formatWidth, formatY1 + formatHeight, "odtOpenDrtGpuOverlay", 1.));
    Format format;
    project->getProjectDefaultFormat(&format);
    ASSERT_EQ(formatX1, format.x1);
    ASSERT_EQ(formatY1, format.y1);
    ASSERT_EQ(formatWidth, format.width());
    ASSERT_EQ(formatHeight, format.height());

    NodePtr node = makeNode();
    ASSERT_TRUE(bool(node));
    ODTOpenDRT* effect = dynamic_cast<ODTOpenDRT*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const dctl::float3 inputs[] = {
        dctl::make_float3(0.0f, 0.0f, 0.0f),
        dctl::make_float3(0.18f, 0.18f, 0.18f),
        dctl::make_float3(0.6f, 0.12f, 0.03f),
    };
    const int tileWidth = 48;
    const int tileHeight = 32;
    const dctl::DctlProgram& preset = dctl::openDrtProgram();
    OpenDrtResetOnExit reset(preset);
    OpenDrtErrorStats cpuStats;
    OpenDrtErrorStats dctlStats;
    int nTile = 0;
    for (int look : { static_cast<int>(OpenDRT::LookPreset::Standard), static_cast<int>(OpenDRT::LookPreset::Umbra) }) {
        for (int enc = 0; enc < OpenDRT::kDisplayEncodingPresetCount; ++enc) {
            const PresetCase c = { look, -1, enc, true };
            const std::string label = presetLabel(c);
            ASSERT_TRUE(applyPresets(node, c)) << label;
            const OpenDRT::Settings s = effect->settingsAt(kTime, ViewIdx(0));
            ASSERT_TRUE(s.tonescaleOverlay) << label;
            const ODTOpenDRTOp::Params params = effect->bakeOpenDRT(kTime, ViewIdx(0));
            for (int level : { 0, 1 }) {
                const RenderScale scale = RenderScale::fromMipmapLevel(level);
                const RectI roi = format.downscalePowerOfTwoSmallestEnclosing(level);
                const GpuQuery query = rgbaQuery(scale);
                ASSERT_TRUE(effect->canRenderOnGpu(query)) << label;
                int onCurve = 0;
                for (const dctl::float3& in : inputs) {
                    dctl::float3 background = dctl::make_float3(0.f, 0.f, 0.f);
                    if (level == 0) {
                        setReference(preset, c, s, false);
                        background = preset.evaluate(in);
                        setReference(preset, c, s, true);
                    }
                    for (int ty = roi.y1; ty < roi.y2; ty += tileHeight) {
                        for (int tx = roi.x1; tx < roi.x2; tx += tileWidth) {
                            const RectI tile(tx, ty, std::min(tx + tileWidth, roi.x2), std::min(ty + tileHeight, roi.y2));
                            GpuParityImage image;
                            image.bounds = tile;
                            image.nComps = 4;
                            image.pixels.resize((std::size_t)tile.width() * tile.height() * 4);
                            for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
                                image.pixels[i] = in.x;
                                image.pixels[i + 1] = in.y;
                                image.pixels[i + 2] = in.z;
                                image.pixels[i + 3] = kAlpha;
                            }
                            GpuViewLayout layout;
                            if (nTile++ % 2) {
                                image.layout.padFloats = 12;
                                image.layout.rowPadFloats = 3;
                                layout.padFloats = 8;
                                layout.rowPadFloats = 5;
                                layout.marginLeft = 3;
                                layout.marginBottom = 2;
                                layout.marginRight = 4;
                                layout.marginTop = 1;
                            }
                            const GpuRunResult run = runRenderGpu(*runtime, *effect, query, std::vector<GpuParityImage>(1, image), nullptr, tile, layout);
                            ASSERT_TRUE(run.ok) << label;
                            EXPECT_EQ(0u, run.writtenOutside) << label;
                            ASSERT_EQ(image.pixels.size(), run.pixels.size()) << label;
                            const std::vector<float> cpu = cpuRows(*effect, params, scale, tile, image.pixels);
                            for (int y = tile.y1; y < tile.y2; ++y) {
                                for (int x = tile.x1; x < tile.x2; ++x) {
                                    const std::size_t i = ((std::size_t)(y - tile.y1) * tile.width() + (x - tile.x1)) * 4;
                                    const float* gpu = &run.pixels[i];
                                    const std::string at = pixelLabel(label + " level " + std::to_string(level), in, x, y);
                                    EXPECT_EQ(kAlpha, gpu[3]) << at;
                                    expectPixelMatches(s, dctl::make_float3(cpu[i], cpu[i + 1], cpu[i + 2]), gpu, cpuStats, at + " against the CPU");
                                    if (level == 0) {
                                        // Resolve counts rows from the top of the frame.
                                        const dctl::float3 want = preset.evaluateAt(formatWidth, formatHeight, x - formatX1, formatHeight - 1 - (y - formatY1), in);
                                        expectPixelMatches(s, want, gpu, dctlStats, at + " against the DCTL");
                                        if (std::fabs(want.y - background.y) > 0.25f) {
                                            ++onCurve;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                if (level == 0) {
                    EXPECT_LT(0, onCurve) << label;
                }
            }
        }
    }
    reportWorst("overlay tiles against the CPU", cpuStats);
    reportWorst("overlay tiles against the DCTL", dctlStats);
    EXPECT_EQ(0, cpuStats.failures);
    EXPECT_EQ(0, dctlStats.failures);
}

#endif // NATRON_HAVE_GPU
