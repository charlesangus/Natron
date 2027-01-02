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
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Color/OpenDRT.h"

#include "OpenDRTParity.h"
#include "OpenDRTReference.h"

NATRON_NAMESPACE_USING

namespace {
using namespace OpenDRT;
using dctl::float3;

struct Module {
    const char* name;
    bool OpenDRT::Settings::* enable;
};

const Module kModules[] = {
    { "Brilliance", &OpenDRT::Settings::enableBrilliance },
    { "Post Brilliance", &OpenDRT::Settings::enablePostBrilliance },
    { "Purity Softclip", &OpenDRT::Settings::enablePuritySoftclip },
    { "Mid Purity", &OpenDRT::Settings::enableMidPurity },
    { "Hue Contrast", &OpenDRT::Settings::enableHueContrast },
    { "Hueshift RGB", &OpenDRT::Settings::enableHueshiftRgb },
    { "Hueshift CMY", &OpenDRT::Settings::enableHueshiftCmy },
};

const DisplayEncodingPreset kEncodings[] = { DisplayEncodingPreset::Rec1886, DisplayEncodingPreset::DciP3D60, DisplayEncodingPreset::Rec2100Pq, DisplayEncodingPreset::Rec2100Hlg };

void
report(const std::string& what,
       const OpenDrtErrorStats& stats)
{
    std::cout << "[ measured ] " << what << ": worst absolute " << stats.worstAbsolute << ", worst relative " << stats.worstRelative << std::endl;
}

std::map<std::string, std::pair<double, double>>
sliderRanges()
{
    std::map<std::string, std::pair<double, double>> ranges = {
        { "tn_Lp", { 100.0, 1000.0 } },
        { "tn_gb", { 0.0, 1.0 } },
        { "pt_hdr", { 0.0, 1.0 } },
        { "tn_Lg", { 3.0, 25.0 } },
    };
    for (const dctl::DctlParamDecl& d : dctl::dctlCommentedParams(dctl::dctlUpstreamPath(dctl::kOpenDrtDctl))) {
        if (d.kind == dctl::ParamKind::SliderFloat) {
            ranges[d.name] = std::make_pair(d.minValue, d.maxValue);
        }
    }
    return ranges;
}

class OpenDRTModulesAlone : public ::testing::TestWithParam<int> { };

TEST_P(OpenDRTModulesAlone, EachModuleAloneMatches)
{
    const dctl::DctlProgram& stick = dctl::openDrtStickshiftProgram();
    OpenDrtResetOnExit reset(stick);
    const std::vector<float3> samples = dctl::openDrtSamples();
    const Module& m = kModules[GetParam()];
    OpenDrtErrorStats stats;
    for (int look = 0; look < kLookPresetCount; ++look) {
        for (DisplayEncodingPreset enc : kEncodings) {
            OpenDRT::Settings s;
            applyLook(s, static_cast<LookPreset>(look));
            applyDisplayEncoding(s, enc);
            s = withoutOptionalModules(s);
            s.*m.enable = true;
            std::ostringstream label;
            label << m.name << " / " << lookPresetLabel(static_cast<LookPreset>(look)) << " / " << displayEncodingPresetLabel(enc);
            expectOpenDrtMatches(s, samples, openDrtCpuTolerance(s), stats, label.str());
        }
    }
    report(m.name, stats);
    EXPECT_EQ(0, stats.failures);
}

INSTANTIATE_TEST_CASE_P(AllModules, OpenDRTModulesAlone, ::testing::Range(0, static_cast<int>(sizeof(kModules) / sizeof(kModules[0]))));

TEST(OpenDRTModules, EveryLookWithAllItsModulesMatches)
{
    const dctl::DctlProgram& stick = dctl::openDrtStickshiftProgram();
    OpenDrtResetOnExit reset(stick);
    const std::vector<float3> samples = dctl::openDrtSamples();
    OpenDrtErrorStats stats;
    for (int look = 0; look < kLookPresetCount; ++look) {
        for (int enc = 0; enc < kDisplayEncodingPresetCount; ++enc) {
            OpenDRT::Settings s;
            applyLook(s, static_cast<LookPreset>(look));
            applyDisplayEncoding(s, static_cast<DisplayEncodingPreset>(enc));
            std::ostringstream label;
            label << lookPresetLabel(static_cast<LookPreset>(look)) << " / " << displayEncodingPresetLabel(static_cast<DisplayEncodingPreset>(enc));
            expectOpenDrtMatches(s, samples, openDrtCpuTolerance(s), stats, label.str());
        }
    }
    report("every look", stats);
    EXPECT_EQ(0, stats.failures);
}

TEST(OpenDRTModules, EverySliderAtItsLimitsMatches)
{
    const dctl::DctlProgram& stick = dctl::openDrtStickshiftProgram();
    OpenDrtResetOnExit reset(stick);
    const std::vector<float3> samples = dctl::openDrtSamples();
    const std::map<std::string, std::pair<double, double>> ranges = sliderRanges();
    OpenDrtErrorStats stats;
    for (const OpenDrtSlider& slider : openDrtSliders()) {
        const auto range = ranges.find(slider.param);
        ASSERT_TRUE(range != ranges.end()) << slider.param;
        for (double limit : { range->second.first, range->second.second }) {
            for (DisplayEncodingPreset enc : kEncodings) {
                OpenDRT::Settings s;
                applyLook(s, LookPreset::Standard);
                applyDisplayEncoding(s, enc);
                s.enableContrastHigh = true;
                s.enableContrastLow = true;
                s.*slider.field = static_cast<float>(limit);
                std::ostringstream label;
                label << slider.param << " = " << limit << " / " << displayEncodingPresetLabel(enc);
                expectOpenDrtMatches(s, samples, openDrtCpuTolerance(s), stats, label.str());
            }
        }
    }
    report("slider limits", stats);
    EXPECT_EQ(0, stats.failures);
}

// With Purity Compress High off, the purity factor is 1 before Mid Purity. An exponent too large
// for any ratio below 1 drives the DCTL's Purity Limit Low to the same factor.
TEST(OpenDRTModules, PurityCompressHighOffLeavesOnlyMidPurity)
{
    const dctl::DctlProgram& stick = dctl::openDrtStickshiftProgram();
    OpenDrtResetOnExit reset(stick);
    std::vector<float3> samples;
    for (const float3& in : dctl::openDrtSamples()) {
        if (std::isfinite(in.x) && std::isfinite(in.y) && std::isfinite(in.z) && std::max({ std::fabs(in.x), std::fabs(in.y), std::fabs(in.z) }) <= 1e4f) {
            samples.push_back(in);
        }
    }
    OpenDrtErrorStats stats;
    int changed = 0;
    for (int look = 0; look < kLookPresetCount; ++look) {
        for (DisplayEncodingPreset enc : kEncodings) {
            OpenDRT::Settings on;
            applyLook(on, static_cast<LookPreset>(look));
            applyDisplayEncoding(on, enc);
            OpenDRT::Settings off = on;
            off.enablePurityCompressHigh = false;

            OpenDRT::Settings limitless = on;
            limitless.purityLimitLow = 1e30f;
            setOpenDrtStickshift(stick, limitless);
            const Baked bakedOff = bake(off);
            const Baked bakedOn = bake(on);
            for (const float3& in : samples) {
                const float3 want = toDisplayLight(off.displayEotf, stick.evaluate(in));
                const float3 got = toDisplayLight(off.displayEotf, renderOpenDrt(bakedOff, in));
                const float w[3] = { want.x, want.y, want.z };
                const float g[3] = { got.x, got.y, got.z };
                for (int k = 0; k < 3; ++k) {
                    if (!stats.check(openDrtCpuTolerance(off), w[k], g[k]) && stats.failures <= 5) {
                        ADD_FAILURE() << lookPresetLabel(static_cast<LookPreset>(look)) << " / " << displayEncodingPresetLabel(enc) << " in (" << in.x << ", " << in.y << ", " << in.z << ") channel " << k << " reference " << w[k] << " port " << g[k];
                    }
                }
                if (!openDrtSameBits(renderOpenDrt(bakedOn, in), renderOpenDrt(bakedOff, in))) {
                    ++changed;
                }
            }
        }
    }
    report("purity compress high off", stats);
    EXPECT_EQ(0, stats.failures);
    EXPECT_LT(0, changed);
}

TEST(OpenDRTModules, PurityCompressHighOffIgnoresThePurityLimits)
{
    OpenDRT::Settings a;
    a.enablePurityCompressHigh = false;
    OpenDRT::Settings b = a;
    b.purityLimitLow = 0.9f;
    b.purityLimitLowR = 0.1f;
    b.purityLimitLowG = 0.7f;
    b.purityLimitLowB = 0.3f;
    b.purityLimitHigh = 0.8f;
    b.purityLimitHighR = 0.2f;
    b.purityLimitHighB = 0.6f;
    const Baked bakedA = bake(a);
    const Baked bakedB = bake(b);
    for (const float3& in : dctl::openDrtSamples()) {
        const float3 ra = renderOpenDrt(bakedA, in);
        const float3 rb = renderOpenDrt(bakedB, in);
        EXPECT_TRUE(openDrtSameBits(ra, rb)) << "in (" << in.x << ", " << in.y << ", " << in.z << ")";
    }
}
} // namespace
