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
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Color/CameraColour.h"
#include "Engine/Nodes/Color/OpenDRT.h"

#include "OpenDRTParity.h"
#include "OpenDRTReference.h"

NATRON_NAMESPACE_USING

namespace {
using namespace OpenDRT;
using dctl::float3;

const float kPeaks[] = { 100.0f, 400.0f, 1000.0f };

std::vector<float>
helperInputs()
{
    std::vector<float> xs;
    for (const float3& s : dctl::syntheticSamples()) {
        xs.push_back(s.x);
        xs.push_back(s.y);
        xs.push_back(s.z);
    }
    return xs;
}

void
report(const char* what,
       const OpenDrtErrorStats& stats)
{
    std::cout << "[ measured ] " << what << ": worst absolute " << stats.worstAbsolute << ", worst relative " << stats.worstRelative << std::endl;
}

class OpenDRTCoreTonescale : public ::testing::TestWithParam<int> { };

TEST_P(OpenDRTCoreTonescale, RenderMatchesTheStickshiftProgram)
{
    const dctl::DctlProgram& stick = dctl::openDrtStickshiftProgram();
    OpenDrtResetOnExit reset(stick);
    const std::vector<float3> samples = dctl::openDrtSamples();
    const int ts = GetParam();
    OpenDrtErrorStats stats[kDisplayEotfCount];
    for (int enc = 0; enc < kDisplayEncodingPresetCount; ++enc) {
        for (float peak : kPeaks) {
            for (int cwp = 0; cwp < kCreativeWhiteCount; ++cwp) {
                OpenDRT::Settings s;
                applyLook(s, LookPreset::Base);
                applyTonescale(s, static_cast<TonescalePreset>(ts));
                applyCreativeWhite(s, static_cast<CreativeWhite>(cwp), 0.25f);
                applyDisplayEncoding(s, static_cast<DisplayEncodingPreset>(enc));
                s.displayPeakLuminance = peak;
                std::ostringstream label;
                label << tonescalePresetLabel(static_cast<TonescalePreset>(ts)) << " / " << displayEncodingPresetLabel(static_cast<DisplayEncodingPreset>(enc)) << " Lp " << peak << " cwp " << cwp;
                OpenDrtErrorStats& st = stats[static_cast<int>(s.displayEotf)];
                expectOpenDrtMatches(withoutOptionalModules(s), samples, openDrtCpuTolerance(s), st, label.str());
            }
        }
    }
    for (int e = 0; e < kDisplayEotfCount; ++e) {
        report((std::string(tonescalePresetLabel(static_cast<TonescalePreset>(ts))) + " eotf " + std::to_string(e)).c_str(), stats[e]);
        EXPECT_EQ(0, stats[e].failures);
    }
}

INSTANTIATE_TEST_CASE_P(AllTonescales, OpenDRTCoreTonescale, ::testing::Range(0, kTonescalePresetCount));

TEST(OpenDRTCore, EveryDisplayGamutAndEotfMatches)
{
    const dctl::DctlProgram& stick = dctl::openDrtStickshiftProgram();
    OpenDrtResetOnExit reset(stick);
    const std::vector<float3> samples = dctl::openDrtSamples();
    for (int eotf = 0; eotf < kDisplayEotfCount; ++eotf) {
        OpenDrtErrorStats stats;
        for (int gamut = 0; gamut < kDisplayGamutCount; ++gamut) {
            for (int clamp = 0; clamp < 2; ++clamp) {
                OpenDRT::Settings s = withoutOptionalModules(OpenDRT::Settings());
                s.displayGamut = static_cast<DisplayGamut>(gamut);
                s.displayEotf = static_cast<DisplayEotf>(eotf);
                s.clamp = clamp != 0;
                std::ostringstream label;
                label << "gamut " << gamut << " eotf " << eotf << " clamp " << clamp;
                expectOpenDrtMatches(s, samples, openDrtCpuTolerance(s), stats, label.str());
            }
        }
        report(("display gamut x clamp, eotf " + std::to_string(eotf)).c_str(), stats);
        EXPECT_EQ(0, stats.failures);
    }
}

TEST(OpenDRTCore, EveryInputGamutAndTransferMatches)
{
    const dctl::DctlProgram& stick = dctl::openDrtStickshiftProgram();
    OpenDrtResetOnExit reset(stick);
    const std::vector<float3> samples = dctl::openDrtSamples();
    OpenDrtErrorStats stats;
    for (int gamut = 0; gamut < kInputGamutCount; ++gamut) {
        for (int tf = 0; tf < kInputTransferCount; ++tf) {
            OpenDRT::Settings s = withoutOptionalModules(OpenDRT::Settings());
            s.inputGamut = static_cast<InputGamut>(gamut);
            s.inputTransferFunction = static_cast<InputTransfer>(tf);
            std::ostringstream label;
            label << "in_gamut " << gamut << " in_oetf " << tf;
            expectOpenDrtMatches(s, samples, openDrtCpuTolerance(s), stats, label.str());
        }
    }
    report("input gamut x transfer", stats);
    EXPECT_EQ(0, stats.failures);
}

TEST(OpenDRTCore, HelpersMatchTheDctl)
{
    const dctl::OpenDrtHelpers& h = dctl::openDrtStickshiftHelpers();
    const std::vector<float> xs = helperInputs();
    const float strengths[] = { 0.0f, 1e-5f, 0.01f, 0.2f, 1.0f, 2.5f };
    int mismatches = 0;
    auto expectSame = [&mismatches](const char* what, float x, float want, float got) {
        if (openDrtBits(want) != openDrtBits(got) && !(std::isnan(want) && std::isnan(got)) && ++mismatches <= 5) {
            ADD_FAILURE() << what << " at " << x << ": reference " << want << " port " << got;
        }
    };
    for (float x : xs) {
        for (float a : strengths) {
            for (float p : { 0.5f, 1.0f, 1.4f }) {
                expectSame("compress_hyperbolic_power", x, h.compressHyperbolicPower(x, a, p), compressHyperbolicPower(x, a, p));
            }
            for (int inv = 0; inv < 2; ++inv) {
                expectSame("compress_toe_quadratic", x, h.compressToeQuadratic(x, a, inv), compressToeQuadratic(x, a, inv != 0));
                for (float w : { 0.25f, 1.0f, 2.0f }) {
                    expectSame("compress_toe_cubic", x, h.compressToeCubic(x, 1.0f + a, w, inv), compressToeCubic(x, 1.0f + a, w, inv != 0));
                }
                for (float pv : { -1.0f, 0.0f, 2.0f }) {
                    expectSame("contrast_high", x, h.contrastHigh(x, 1.0f + a, pv, 0.5f, inv), contrastHigh(x, 1.0f + a, pv, 0.5f, inv != 0));
                }
            }
            expectSame("softplus", x, h.softplus(x, a), softplus(x, a));
        }
    }
    EXPECT_EQ(0, mismatches);
}

TEST(OpenDRTCore, DisplayGamutWhitepointMatchesTheDctl)
{
    const dctl::OpenDrtHelpers& h = dctl::openDrtStickshiftHelpers();
    const std::vector<float3> samples = dctl::openDrtSamples();
    int mismatches = 0;
    for (int gamut = 0; gamut < kDisplayGamutCount; ++gamut) {
        for (int cwp = 0; cwp < kCreativeWhiteCount; ++cwp) {
            for (float lm : { 0.0f, 0.25f, 1.0f }) {
                for (const float3& in : samples) {
                    const float tsn = std::fabs(in.x) + 0.01f;
                    const float3 want = h.displayGamutWhitepoint(in, tsn, lm, gamut, cwp);
                    float got[3] = { in.x, in.y, in.z };
                    displayGamutWhitepoint(got, tsn, lm, static_cast<DisplayGamut>(gamut), static_cast<CreativeWhite>(cwp));
                    if (!openDrtSameBits(want, dctl::make_float3(got[0], got[1], got[2])) && ++mismatches <= 5) {
                        ADD_FAILURE() << "gamut " << gamut << " cwp " << cwp << " lm " << lm << " in (" << in.x << ", " << in.y << ", " << in.z << "): reference (" << want.x << ", " << want.y << ", " << want.z << ") port (" << got[0] << ", " << got[1] << ", " << got[2] << ")";
                    }
                }
            }
        }
    }
    EXPECT_EQ(0, mismatches);
}

TEST(OpenDRTCore, EncodeDisplayMatchesTheDctlEotfs)
{
    const dctl::OpenDrtHelpers& h = dctl::openDrtStickshiftHelpers();
    int mismatches = 0;
    for (const float3& in : dctl::syntheticSamples()) {
        const float3 pq = h.eotfPq(in, 1);
        const float3 hlg = h.eotfHlg(in, 1);
        float gotPq[3] = { in.x, in.y, in.z };
        float gotHlg[3] = { in.x, in.y, in.z };
        CameraColour::encodeDisplay(CameraColour::DisplayEncoding::PQ, gotPq);
        CameraColour::encodeDisplay(CameraColour::DisplayEncoding::HLG, gotHlg);
        if (!openDrtSameBits(pq, dctl::make_float3(gotPq[0], gotPq[1], gotPq[2])) && ++mismatches <= 5) {
            ADD_FAILURE() << "PQ at (" << in.x << ", " << in.y << ", " << in.z << "): reference (" << pq.x << ", " << pq.y << ", " << pq.z << ") port (" << gotPq[0] << ", " << gotPq[1] << ", " << gotPq[2] << ")";
        }
        if (!openDrtSameBits(hlg, dctl::make_float3(gotHlg[0], gotHlg[1], gotHlg[2])) && ++mismatches <= 5) {
            ADD_FAILURE() << "HLG at (" << in.x << ", " << in.y << ", " << in.z << "): reference (" << hlg.x << ", " << hlg.y << ", " << hlg.z << ") port (" << gotHlg[0] << ", " << gotHlg[1] << ", " << gotHlg[2] << ")";
        }
    }
    EXPECT_EQ(0, mismatches);
}
} // namespace
