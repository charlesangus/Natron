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
#include <iostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "Tests/BaseTest.h"
#include "Tests/NativeParity.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/ODTOpenDRT.h"
#include "Engine/Nodes/Color/OpenDRT.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

#include "DctlReference.h"
#include "OpenDRTParity.h"
#include "OpenDRTReference.h"

NATRON_NAMESPACE_USING

// What the node is set to through its knobs, in the order a user would: look, tonescale,
// creative white, display encoding, then the input and the sliders. A negative field is left as
// the presets leave it.
struct ODTOpenDRTParityCase {
    std::string name;
    int look;
    int tonescale;
    int creativeWhite;
    float creativeWhiteLimit;
    int encoding;
    int inputGamut;
    int inputTransfer;
    float peakLuminance;
    float greyBoost;
    float hdrPurity;
    bool overlay;
};

static void
PrintTo(const ODTOpenDRTParityCase& c,
        std::ostream* os)
{
    *os << c.name;
}

namespace {

const double kTime = 1.;

ODTOpenDRTParityCase
baseCase(const std::string& name)
{
    ODTOpenDRTParityCase c;
    c.name = name;
    c.look = static_cast<int>(OpenDRT::LookPreset::Standard);
    c.tonescale = -1;
    c.creativeWhite = -1;
    c.creativeWhiteLimit = 0.f;
    c.encoding = static_cast<int>(OpenDRT::DisplayEncodingPreset::Rec1886);
    c.inputGamut = static_cast<int>(OpenDRT::InputGamut::FilmlightEGamut);
    c.inputTransfer = static_cast<int>(OpenDRT::InputTransfer::Linear);
    c.peakLuminance = -1.f;
    c.greyBoost = -1.f;
    c.hdrPurity = -1.f;
    c.overlay = false;
    return c;
}

bool
isHdr(int encoding)
{
    const OpenDRT::DisplayEncodingPreset e = static_cast<OpenDRT::DisplayEncodingPreset>(encoding);

    return (e == OpenDRT::DisplayEncodingPreset::Rec2100Pq) || (e == OpenDRT::DisplayEncodingPreset::Rec2100Hlg) || (e == OpenDRT::DisplayEncodingPreset::DolbyPq);
}

std::vector<ODTOpenDRTParityCase>
lookCases()
{
    std::vector<ODTOpenDRTParityCase> cases;
    for (int look = 0; look < OpenDRT::kLookPresetCount; ++look) {
        for (int enc = 0; enc < OpenDRT::kDisplayEncodingPresetCount; ++enc) {
            ODTOpenDRTParityCase c = baseCase(std::string(OpenDRT::lookPresetLabel(static_cast<OpenDRT::LookPreset>(look))) + " / " + OpenDRT::displayEncodingPresetLabel(static_cast<OpenDRT::DisplayEncodingPreset>(enc)));
            c.look = look;
            c.encoding = enc;
            cases.push_back(c);
        }
    }
    return cases;
}

std::vector<ODTOpenDRTParityCase>
tonescaleCases()
{
    std::vector<ODTOpenDRTParityCase> cases;
    for (int ts = 0; ts < OpenDRT::kTonescalePresetCount; ++ts) {
        ODTOpenDRTParityCase c = baseCase(OpenDRT::tonescalePresetLabel(static_cast<OpenDRT::TonescalePreset>(ts)));
        c.tonescale = ts;
        cases.push_back(c);
    }
    return cases;
}

std::vector<ODTOpenDRTParityCase>
creativeWhiteCases()
{
    std::vector<ODTOpenDRTParityCase> cases;
    for (int cwp = 0; cwp < OpenDRT::kCreativeWhiteCount; ++cwp) {
        ODTOpenDRTParityCase c = baseCase("creative white " + std::to_string(cwp));
        c.creativeWhite = cwp;
        c.creativeWhiteLimit = 0.4f;
        cases.push_back(c);
    }
    return cases;
}

std::vector<ODTOpenDRTParityCase>
inputCases()
{
    std::vector<ODTOpenDRTParityCase> cases;
    for (int g = 0; g < OpenDRT::kInputGamutCount; ++g) {
        for (int tf = 0; tf < OpenDRT::kInputTransferCount; ++tf) {
            ODTOpenDRTParityCase c = baseCase("input gamut " + std::to_string(g) + " transfer " + std::to_string(tf));
            c.inputGamut = g;
            c.inputTransfer = tf;
            cases.push_back(c);
        }
    }
    return cases;
}

std::vector<ODTOpenDRTParityCase>
sweepCases()
{
    std::vector<ODTOpenDRTParityCase> cases;
    for (int enc : { static_cast<int>(OpenDRT::DisplayEncodingPreset::Rec1886), static_cast<int>(OpenDRT::DisplayEncodingPreset::Rec2100Pq), static_cast<int>(OpenDRT::DisplayEncodingPreset::Rec2100Hlg) }) {
        const std::string encName = OpenDRT::displayEncodingPresetLabel(static_cast<OpenDRT::DisplayEncodingPreset>(enc));
        for (float lp : { 100.f, 250.f, 600.f, 1000.f }) {
            ODTOpenDRTParityCase c = baseCase(encName + " Lp " + std::to_string(lp));
            c.encoding = enc;
            c.peakLuminance = lp;
            cases.push_back(c);
        }
        for (float gb : { 0.f, 0.13f, 0.5f, 1.f }) {
            ODTOpenDRTParityCase c = baseCase(encName + " grey boost " + std::to_string(gb));
            c.encoding = enc;
            c.peakLuminance = 1000.f;
            c.greyBoost = gb;
            cases.push_back(c);
        }
        for (float pt : { 0.f, 0.5f, 1.f }) {
            ODTOpenDRTParityCase c = baseCase(encName + " HDR purity " + std::to_string(pt));
            c.encoding = enc;
            c.peakLuminance = 1000.f;
            c.hdrPurity = pt;
            cases.push_back(c);
        }
    }
    return cases;
}

std::vector<ODTOpenDRTParityCase>
overlayCases()
{
    std::vector<ODTOpenDRTParityCase> cases;
    for (int look : { static_cast<int>(OpenDRT::LookPreset::Standard), static_cast<int>(OpenDRT::LookPreset::Umbra) }) {
        for (int enc = 0; enc < OpenDRT::kDisplayEncodingPresetCount; ++enc) {
            ODTOpenDRTParityCase c = baseCase(std::string("overlay ") + OpenDRT::lookPresetLabel(static_cast<OpenDRT::LookPreset>(look)) + " / " + OpenDRT::displayEncodingPresetLabel(static_cast<OpenDRT::DisplayEncodingPreset>(enc)));
            c.look = look;
            c.encoding = enc;
            c.overlay = true;
            cases.push_back(c);
        }
    }
    return cases;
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

// The node's kernel over one row of RGB pixels starting at (x0, y).
std::vector<float>
runRow(const ODTOpenDRT* effect,
       const ODTOpenDRTOp::Params& params,
       const std::vector<float>& src,
       int x0,
       int y)
{
    std::vector<float> dst(src.size(), 0.f);
    RowIO io;
    io.nSrc = 1;
    io.src[0] = src.data();
    io.dst = dst.data();
    io.x0 = x0;
    io.y = y;
    io.width = (int)(src.size() / 3);
    io.nComps = 3;
    io.channels = std::bitset<4>(0x7);
    effect->openDrtRow(params, io);

    return dst;
}

} // namespace

class NativeODTOpenDRTParityTest
    : public BaseTest,
      public ::testing::WithParamInterface<ODTOpenDRTParityCase> {
protected:
    NodePtr makeNode()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTOPENDRT), PLUGIN_MAJOR_NATRON_ODTOPENDRT);
        EXPECT_TRUE(bool(node));

        return node;
    }

    bool apply(const NodePtr& node,
               const ODTOpenDRTParityCase& c)
    {
        bool ok = pickPreset(node, kODTOpenDRTParamLookPreset, c.look);
        if (c.tonescale >= 0) {
            ok = ok && pickPreset(node, kODTOpenDRTParamTonescalePreset, c.tonescale);
        }
        if (c.creativeWhite >= 0) {
            ok = ok && setKnobValues(node, "creativeWhite", std::vector<double>(1, c.creativeWhite));
            ok = ok && setKnobValues(node, "creativeWhiteLimit", std::vector<double>(1, c.creativeWhiteLimit));
        }
        ok = ok && pickPreset(node, kODTOpenDRTParamDisplayEncodingPreset, c.encoding);
        ok = ok && setKnobValues(node, "inputGamut", std::vector<double>(1, c.inputGamut));
        ok = ok && setKnobValues(node, "inputTransferFunction", std::vector<double>(1, c.inputTransfer));
        if (c.peakLuminance >= 0.f) {
            ok = ok && setKnobValues(node, "displayPeakLuminance", std::vector<double>(1, c.peakLuminance));
        }
        if (c.greyBoost >= 0.f) {
            ok = ok && setKnobValues(node, "HDRGreyBoost", std::vector<double>(1, c.greyBoost));
        }
        if (c.hdrPurity >= 0.f) {
            ok = ok && setKnobValues(node, "HDRPurity", std::vector<double>(1, c.hdrPurity));
        }
        ok = ok && setKnobValues(node, "tonescaleOverlay", std::vector<double>(1, c.overlay ? 1. : 0.));

        return ok;
    }

    // The DCTL as shipped, driven by its own preset menus. Its peak luminance is a slider in
    // every mode, so it is given what the node's encoding preset writes: 1000 nits for the HDR
    // encodings, 100 otherwise.
    static void setReference(const dctl::DctlProgram& p,
                             const ODTOpenDRTParityCase& c)
    {
        p.reset();
        p.set("in_gamut", c.inputGamut);
        p.set("in_oetf", c.inputTransfer);
        p.set("tn_Lp", (c.peakLuminance >= 0.f) ? c.peakLuminance : (isHdr(c.encoding) ? 1000.f : 100.f));
        if (c.greyBoost >= 0.f) {
            p.set("tn_gb", c.greyBoost);
        }
        if (c.hdrPurity >= 0.f) {
            p.set("pt_hdr", c.hdrPurity);
        }
        p.set("crv_enable", c.overlay ? 1 : 0);
        p.set("look_preset", c.look);
        p.set("tonescale_preset", c.tonescale + 1);
        p.set("_cwp", c.creativeWhite + 1);
        if (c.creativeWhite >= 0) {
            p.set("_cwp_lm", c.creativeWhiteLimit);
        }
        p.set("display_encoding_preset", c.encoding);
    }
};

// The node, set through its knobs, renders what the shipped DCTL renders from the same preset
// picks, in display light.
TEST_P(NativeODTOpenDRTParityTest, MatchesTheDctlPresetMode)
{
    const ODTOpenDRTParityCase& c = GetParam();
    NodePtr node = makeNode();
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(apply(node, c)) << c.name;
    ODTOpenDRT* effect = dynamic_cast<ODTOpenDRT*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const OpenDRT::Settings s = effect->settingsAt(kTime, ViewIdx(0));
    EXPECT_EQ(c.overlay, s.tonescaleOverlay);
    const ParityTolerance& tolerance = openDrtCpuTolerance(s);
    const ODTOpenDRTOp::Params params = effect->bakeOpenDRT(kTime, ViewIdx(0));

    const dctl::DctlProgram& preset = dctl::openDrtProgram();
    OpenDrtResetOnExit reset(preset);
    setReference(preset, c);
    OpenDrtErrorStats stats;

    if (!c.overlay) {
        const std::vector<dctl::float3> samples = dctl::openDrtSamples();
        std::vector<float> row;
        for (const dctl::float3& in : samples) {
            row.push_back(in.x);
            row.push_back(in.y);
            row.push_back(in.z);
        }
        const std::vector<float> got = runRow(effect, params, row, 0, 0);
        for (std::size_t i = 0; i < samples.size(); ++i) {
            const dctl::float3& in = samples[i];
            const dctl::float3 want = toDisplayLight(s.displayEotf, preset.evaluate(in));
            const dctl::float3 port = toDisplayLight(s.displayEotf, dctl::make_float3(got[i * 3], got[i * 3 + 1], got[i * 3 + 2]));
            const float w[3] = { want.x, want.y, want.z };
            const float g[3] = { port.x, port.y, port.z };
            for (int k = 0; k < 3; ++k) {
                if (!stats.check(tolerance, w[k], g[k]) && (stats.failures <= 5)) {
                    ADD_FAILURE() << c.name << " in (" << in.x << ", " << in.y << ", " << in.z << ") channel " << k << " reference " << w[k] << " node " << g[k];
                }
            }
        }
    } else {
        // With no input the node draws the overlay over the project's format. Every row of a few
        // columns is checked, so the curve's line is crossed in each.
        Format format;
        getApp()->getProject()->getProjectDefaultFormat(&format);
        const int width = format.width();
        const int height = format.height();
        ASSERT_GT(width, 0);
        ASSERT_GT(height, 0);
        const dctl::float3 inputs[] = {
            dctl::make_float3(0.0f, 0.0f, 0.0f),
            dctl::make_float3(0.18f, 0.18f, 0.18f),
            dctl::make_float3(0.6f, 0.12f, 0.03f),
        };
        int onCurve = 0;
        for (const dctl::float3& in : inputs) {
            const dctl::float3 background = preset.evaluate(in);
            for (int column = 0; column < 8; ++column) {
                const int x = format.x1 + (width - 1) * column / 7;
                for (int y = format.y1; y < format.y1 + height; ++y) {
                    const std::vector<float> got = runRow(effect, params, std::vector<float> { in.x, in.y, in.z }, x, y);
                    const dctl::float3 wantCode = preset.evaluateAt(width, height, x - format.x1, height - 1 - (y - format.y1), in);
                    const dctl::float3 want = toDisplayLight(s.displayEotf, wantCode);
                    const dctl::float3 port = toDisplayLight(s.displayEotf, dctl::make_float3(got[0], got[1], got[2]));
                    const float w[3] = { want.x, want.y, want.z };
                    const float g[3] = { port.x, port.y, port.z };
                    for (int k = 0; k < 3; ++k) {
                        if (!stats.check(tolerance, w[k], g[k]) && (stats.failures <= 5)) {
                            ADD_FAILURE() << c.name << " in (" << in.x << ", " << in.y << ", " << in.z << ") at (" << x << ", " << y << ") channel " << k << " reference " << w[k] << " node " << g[k];
                        }
                    }
                    if (std::fabs(wantCode.y - background.y) > 0.25f) {
                        ++onCurve;
                    }
                }
            }
        }
        EXPECT_LT(0, onCurve) << c.name;
    }
    std::cout << "[ measured ] " << c.name << ": worst absolute " << stats.worstAbsolute << ", worst relative " << stats.worstRelative << std::endl;
    EXPECT_EQ(0, stats.failures) << c.name;
}

INSTANTIATE_TEST_CASE_P(LooksByEncoding, NativeODTOpenDRTParityTest, ::testing::ValuesIn(lookCases()));
INSTANTIATE_TEST_CASE_P(Tonescales, NativeODTOpenDRTParityTest, ::testing::ValuesIn(tonescaleCases()));
INSTANTIATE_TEST_CASE_P(CreativeWhites, NativeODTOpenDRTParityTest, ::testing::ValuesIn(creativeWhiteCases()));
INSTANTIATE_TEST_CASE_P(InputGamutsByTransfer, NativeODTOpenDRTParityTest, ::testing::ValuesIn(inputCases()));
INSTANTIATE_TEST_CASE_P(DisplaySliders, NativeODTOpenDRTParityTest, ::testing::ValuesIn(sweepCases()));
INSTANTIATE_TEST_CASE_P(TonescaleOverlay, NativeODTOpenDRTParityTest, ::testing::ValuesIn(overlayCases()));
