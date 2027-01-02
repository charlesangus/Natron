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

#include <map>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Color/OpenDRT.h"

#include "OpenDRTParity.h"
#include "OpenDRTReference.h"

NATRON_NAMESPACE_USING

namespace {
using namespace OpenDRT;
using dctl::float3;

std::map<std::string, double>
snapshot(const OpenDRT::Settings& s)
{
    const dctl::DctlProgram& p = dctl::openDrtStickshiftProgram();
    setOpenDrtStickshift(p, s);
    std::map<std::string, double> values;
    for (const std::string& name : p.paramNames()) {
        values[name] = p.get(name);
    }
    p.reset();
    return values;
}

std::set<std::string>
changedParams(const OpenDRT::Settings& before,
              const OpenDRT::Settings& after)
{
    const std::map<std::string, double> a = snapshot(before);
    const std::map<std::string, double> b = snapshot(after);
    std::set<std::string> changed;
    for (const auto& kv : a) {
        if (b.at(kv.first) != kv.second) {
            changed.insert(kv.first);
        }
    }
    return changed;
}

// A state in which every control differs from what any preset writes.
OpenDRT::Settings
scrambled()
{
    OpenDRT::Settings s;
    s.inputGamut = InputGamut::ArriWideGamut4;
    s.inputTransferFunction = InputTransfer::ArriLogC4;
    s.displayPeakLuminance = 555.0f;
    s.hdrGreyBoost = 0.77f;
    s.hdrPurity = 0.11f;
    s.displayGreyLuminance = 21.0f;
    s.tonescaleOverlay = true;
    s.clamp = false;
    s.contrast = 1.99f;
    s.shoulderClip = 0.91f;
    s.toe = 0.099f;
    s.offset = 0.019f;
    s.contrastHigh = -0.93f;
    s.contrastHighPivot = 3.9f;
    s.contrastHighStrength = 3.7f;
    s.contrastLow = 2.9f;
    s.contrastLowWidth = 1.9f;
    s.creativeWhiteLimit = 0.93f;
    s.renderSpaceStrength = 0.59f;
    s.renderSpaceWeightR = 0.79f;
    s.renderSpaceWeightB = 0.01f;
    s.purityLimitLow = 0.97f;
    s.purityLimitLowR = 0.97f;
    s.purityLimitLowG = 0.97f;
    s.purityLimitLowB = 0.97f;
    s.purityLimitHigh = 0.97f;
    s.purityLimitHighR = 0.97f;
    s.purityLimitHighB = 0.97f;
    s.puritySoftclipC = 0.24f;
    s.puritySoftclipM = 0.24f;
    s.puritySoftclipY = 0.24f;
    s.midPurityLow = 1.97f;
    s.midPurityLowRange = 0.97f;
    s.midPurityLowStrength = 0.97f;
    s.midPurityHigh = -0.03f;
    s.midPurityHighRange = 0.97f;
    s.midPurityHighStrength = 0.97f;
    s.brilliance = 1.97f;
    s.brillianceR = 1.97f;
    s.brillianceG = 1.97f;
    s.brillianceB = 1.97f;
    s.brillianceRange = 0.97f;
    s.brillianceStrength = 0.97f;
    s.brilliancePost = -0.97f;
    s.postBrillianceR = -2.97f;
    s.postBrillianceG = -2.97f;
    s.postBrillianceB = -2.97f;
    s.hueContrastR = 1.97f;
    s.hueContrastRRange = 0.97f;
    s.hueshiftR = 0.97f;
    s.hueshiftRRange = 1.97f;
    s.hueshiftG = 0.97f;
    s.hueshiftGRange = 1.97f;
    s.hueshiftB = 0.97f;
    s.hueshiftBRange = 3.97f;
    s.hueshiftC = 0.97f;
    s.hueshiftCRange = 0.97f;
    s.hueshiftM = 0.97f;
    s.hueshiftMRange = 0.97f;
    s.hueshiftY = 0.97f;
    s.hueshiftYRange = 0.97f;
    return s;
}

std::vector<std::string>
activeLabels(const char* param)
{
    std::vector<std::string> labels;
    for (const dctl::DctlComboEntry& e : dctl::dctlComboEntries(dctl::dctlUpstreamPath(dctl::kOpenDrtDctl), param)) {
        labels.push_back(e.label);
    }
    return labels;
}
} // namespace

TEST(OpenDRTPresets, LabelsMatchTheDctlMenus)
{
    const std::vector<std::string> looks = activeLabels("look_preset");
    ASSERT_EQ(looks.size() + 1, static_cast<size_t>(kLookPresetCount));
    for (size_t i = 0; i < looks.size(); ++i) {
        EXPECT_EQ(looks[i], lookPresetLabel(static_cast<LookPreset>(i)));
    }
    EXPECT_STREQ("Base", lookPresetLabel(LookPreset::Base));

    const std::vector<std::string> tonescales = activeLabels("tonescale_preset");
    ASSERT_EQ(tonescales.size(), static_cast<size_t>(kTonescalePresetCount + 1));
    EXPECT_EQ("USE LOOK PRESET", tonescales[0]);
    for (int i = 0; i < kTonescalePresetCount; ++i) {
        EXPECT_EQ(tonescales[i + 1], tonescalePresetLabel(static_cast<TonescalePreset>(i)));
    }

    const std::vector<std::string> encodings = activeLabels("display_encoding_preset");
    ASSERT_EQ(encodings.size(), static_cast<size_t>(kDisplayEncodingPresetCount));
    for (int i = 0; i < kDisplayEncodingPresetCount; ++i) {
        EXPECT_EQ(encodings[i], displayEncodingPresetLabel(static_cast<DisplayEncodingPreset>(i)));
    }
}

TEST(OpenDRTPresets, DefaultsAreTheStandardLookWithRec1886)
{
    OpenDRT::Settings applied = scrambled();
    applied.inputGamut = InputGamut::FilmlightEGamut;
    applied.inputTransferFunction = InputTransfer::Linear;
    applied.hdrGreyBoost = 0.13f;
    applied.hdrPurity = 0.5f;
    applied.displayGreyLuminance = 10.0f;
    applied.tonescaleOverlay = false;
    applyLook(applied, LookPreset::Standard);
    applyDisplayEncoding(applied, DisplayEncodingPreset::Rec1886);
    EXPECT_EQ(snapshot(applied), snapshot(OpenDRT::Settings()));
}

TEST(OpenDRTPresets, DefaultsMatchTheDctlDefaultsBesidesTheInput)
{
    const dctl::DctlProgram& preset = dctl::openDrtProgram();
    OpenDrtResetOnExit reset(preset);
    const OpenDRT::Settings s;
    EXPECT_EQ(static_cast<float>(preset.paramDefault("tn_Lp")), s.displayPeakLuminance);
    EXPECT_EQ(static_cast<float>(preset.paramDefault("tn_gb")), s.hdrGreyBoost);
    EXPECT_EQ(static_cast<float>(preset.paramDefault("pt_hdr")), s.hdrPurity);
    EXPECT_EQ(static_cast<float>(preset.paramDefault("tn_Lg")), s.displayGreyLuminance);
    EXPECT_EQ(preset.paramDefault("crv_enable"), s.tonescaleOverlay ? 1.0 : 0.0);
    EXPECT_EQ(static_cast<float>(preset.paramDefault("_cwp_lm")), s.creativeWhiteLimit);
    EXPECT_EQ(InputGamut::FilmlightEGamut, s.inputGamut);
    EXPECT_EQ(InputTransfer::Linear, s.inputTransferFunction);
}

TEST(OpenDRTPresets, EachPresetWritesOnlyItsOwnControls)
{
    const std::set<std::string> tonescaleParams = {
        "_tn_con",
        "_tn_sh",
        "_tn_toe",
        "_tn_off",
        "_tn_hcon_enable",
        "_tn_hcon",
        "_tn_hcon_pv",
        "_tn_hcon_st",
        "_tn_lcon_enable",
        "_tn_lcon",
        "_tn_lcon_w",
    };
    const std::set<std::string> displayParams = { "_tn_su", "_display_gamut", "_eotf", "tn_Lp", "_clamp" };
    const std::set<std::string> notLook = {
        "in_gamut",
        "in_oetf",
        "tn_Lp",
        "tn_gb",
        "pt_hdr",
        "tn_Lg",
        "crv_enable",
        "_clamp",
        "_tn_su",
        "_display_gamut",
        "_eotf",
    };
    const OpenDRT::Settings base = scrambled();

    for (int i = 0; i < kLookPresetCount; ++i) {
        OpenDRT::Settings s = base;
        applyLook(s, static_cast<LookPreset>(i));
        for (const std::string& name : changedParams(base, s)) {
            EXPECT_EQ(0u, notLook.count(name)) << lookPresetLabel(static_cast<LookPreset>(i)) << " wrote " << name;
        }
    }
    for (int i = 0; i < kTonescalePresetCount; ++i) {
        OpenDRT::Settings s = base;
        applyTonescale(s, static_cast<TonescalePreset>(i));
        for (const std::string& name : changedParams(base, s)) {
            EXPECT_EQ(1u, tonescaleParams.count(name)) << tonescalePresetLabel(static_cast<TonescalePreset>(i)) << " wrote " << name;
        }
    }
    for (int i = 0; i < kDisplayEncodingPresetCount; ++i) {
        OpenDRT::Settings s = base;
        applyDisplayEncoding(s, static_cast<DisplayEncodingPreset>(i));
        for (const std::string& name : changedParams(base, s)) {
            EXPECT_EQ(1u, displayParams.count(name)) << displayEncodingPresetLabel(static_cast<DisplayEncodingPreset>(i)) << " wrote " << name;
        }
        EXPECT_TRUE(s.clamp) << displayEncodingPresetLabel(static_cast<DisplayEncodingPreset>(i));
    }
    OpenDRT::Settings s = base;
    applyCreativeWhite(s, CreativeWhite::D50, 0.5f);
    EXPECT_EQ((std::set<std::string> { "_cwp", "_cwp_lm" }), changedParams(base, s));
}

TEST(OpenDRTPresets, HdrEncodingsSetThePeakLuminanceTo1000)
{
    for (int i = 0; i < kDisplayEncodingPresetCount; ++i) {
        const DisplayEncodingPreset e = static_cast<DisplayEncodingPreset>(i);
        OpenDRT::Settings s;
        s.displayPeakLuminance = 555.0f;
        applyDisplayEncoding(s, e);
        const bool hdr = e == DisplayEncodingPreset::Rec2100Pq || e == DisplayEncodingPreset::Rec2100Hlg || e == DisplayEncodingPreset::DolbyPq;
        EXPECT_EQ(hdr ? 1000.0f : 100.0f, s.displayPeakLuminance) << displayEncodingPresetLabel(e);
        EXPECT_EQ(hdr, s.displayEotf == DisplayEotf::PQ || s.displayEotf == DisplayEotf::HLG) << displayEncodingPresetLabel(e);
    }
}

// Preset mode takes the peak luminance from its own slider, so it is given the value the port's
// display preset wrote; everything else comes from the preset menus.
TEST(OpenDRTPresets, AppliedSettingsReproducePresetMode)
{
    const dctl::DctlProgram& preset = dctl::openDrtProgram();
    const dctl::DctlProgram& stick = dctl::openDrtStickshiftProgram();
    OpenDrtResetOnExit resetPreset(preset);
    OpenDrtResetOnExit resetStick(stick);
    const std::vector<float3> samples = dctl::openDrtSamples();
    const float cwpLimit = 0.4f;

    int mismatches = 0;
    for (int look = 0; look < kLookPresetCount; ++look) {
        for (int ts = 0; ts <= kTonescalePresetCount; ++ts) {
            for (int enc = 0; enc < kDisplayEncodingPresetCount; ++enc) {
                for (int cwp = 0; cwp <= kCreativeWhiteCount; ++cwp) {
                    OpenDRT::Settings s;
                    applyLook(s, static_cast<LookPreset>(look));
                    if (ts > 0) {
                        applyTonescale(s, static_cast<TonescalePreset>(ts - 1));
                    }
                    if (cwp > 0) {
                        applyCreativeWhite(s, static_cast<CreativeWhite>(cwp - 1), cwpLimit);
                    }
                    applyDisplayEncoding(s, static_cast<DisplayEncodingPreset>(enc));

                    preset.set("in_gamut", static_cast<int>(s.inputGamut));
                    preset.set("in_oetf", static_cast<int>(s.inputTransferFunction));
                    preset.set("tn_Lp", s.displayPeakLuminance);
                    preset.set("look_preset", look);
                    preset.set("tonescale_preset", ts);
                    preset.set("_cwp", cwp);
                    preset.set("_cwp_lm", cwpLimit);
                    preset.set("display_encoding_preset", enc);
                    setOpenDrtStickshift(stick, s);

                    for (const float3& in : samples) {
                        const float3 want = preset.evaluate(in);
                        const float3 got = stick.evaluate(in);
                        if (!openDrtSameBits(want, got) && ++mismatches <= 5) {
                            ADD_FAILURE() << "look " << look << " tonescale " << ts << " encoding " << enc << " cwp " << cwp << " in (" << in.x << ", " << in.y << ", " << in.z << "): preset (" << want.x << ", " << want.y << ", " << want.z << ") stickshift (" << got.x << ", " << got.y << ", " << got.z << ")";
                        }
                    }
                }
            }
        }
    }
    EXPECT_EQ(0, mismatches);
}
