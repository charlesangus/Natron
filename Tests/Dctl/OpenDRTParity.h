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

#ifndef NATRON_TESTS_DCTL_OPENDRTPARITY_H
#define NATRON_TESTS_DCTL_OPENDRTPARITY_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "Engine/Nodes/Color/OpenDRT.h"
#include "Tests/NativeParity.h"

#include "OpenDRTReference.h"

NATRON_NAMESPACE_ENTER

// Applied in display light, after both sides are decoded by the display EOTF. The port converts the
// input with the library's double matrix in one step where the DCTL multiplies two float matrices,
// so the two differ by float rounding that the tonescale and purity stages carry through. Worst
// measured: 2.5e-6 for the power and HLG encodings and 1.2e-5 for PQ, where 1.0 is 10000 nits.
inline const ParityTolerance kOpenDRTCpuTolerance = ParityTolerance::make(0., 3e-6);
inline const ParityTolerance kOpenDRTCpuPqTolerance = ParityTolerance::make(0., 2e-5);
// Log-encoded inputs near the top of their code range decode to hundreds or more, where that matrix
// rounding is larger in absolute terms and the look's modules carry it to a channel the tonescale
// holds near the display maximum. Worst measured, with the Standard look: 5.3e-6.
inline const ParityTolerance kOpenDRTCpuLogInputTolerance = ParityTolerance::make(0., 1e-5);

// Without the clamp, negative achromatic inputs keep their RGB ratios of -1 through the purity
// lerp. Their hue is undefined, so the input rounding moves the hue windows that weight the purity
// limit. Worst measured: 5.6e-5.
inline const ParityTolerance kOpenDRTUnclampedTolerance = ParityTolerance::make(0., 1e-4);

// The overlay blends the picture towards white, where PQ decodes most steeply, so the picture's
// rounding grows in display light. Worst measured: 6.6e-5.
inline const ParityTolerance kOpenDRTOverlayPqTolerance = ParityTolerance::make(0., 1e-4);

inline const ParityTolerance&
openDrtCpuTolerance(const OpenDRT::Settings& s)
{
    if (!s.clamp) {
        return kOpenDRTUnclampedTolerance;
    }
    if (s.displayEotf == OpenDRT::DisplayEotf::PQ) {
        return s.tonescaleOverlay ? kOpenDRTOverlayPqTolerance : kOpenDRTCpuPqTolerance;
    }
    if (s.inputTransferFunction != OpenDRT::InputTransfer::Linear) {
        return kOpenDRTCpuLogInputTolerance;
    }
    return kOpenDRTCpuTolerance;
}

// The GPU render against the CPU one, and against the DCTL, in display light. The GPU's pow, exp2,
// exp and log are within a few ulp rather than correctly rounded, and the tonescale and purity
// stages carry that through. Worst measured on lavapipe: 5.2e-6 for the power and HLG encodings,
// against the CPU core and the DCTL alike, and 1.1e-5 for PQ.
inline const ParityTolerance kOpenDRTGpuTolerance = ParityTolerance::make(0., 1e-5).flushing();
inline const ParityTolerance kOpenDRTGpuPqTolerance = ParityTolerance::make(0., 3e-5).flushing();
// Log-encoded inputs near the top of their code range decode to tens of thousands, where the
// GPU's exp2 is a few ulp out of a value the tonescale then rolls off at the display maximum.
// Worst measured: 5.2e-5.
inline const ParityTolerance kOpenDRTGpuLogInputTolerance = ParityTolerance::make(0., 1e-4).flushing();
// The overlay's line is a Gaussian of the distance to the curve in rows, so a few ulp of the
// curve's value, scaled by the frame height, moves the line's edge pixels. Worst measured on a
// 36-row frame: 5.1e-4.
inline const ParityTolerance kOpenDRTGpuOverlayTolerance = ParityTolerance::make(0., 1e-3).flushing();

inline const ParityTolerance&
openDrtGpuTolerance(const OpenDRT::Settings& s)
{
    if (s.tonescaleOverlay) {
        return kOpenDRTGpuOverlayTolerance;
    }
    if (s.inputTransferFunction != OpenDRT::InputTransfer::Linear) {
        return kOpenDRTGpuLogInputTolerance;
    }
    if (s.displayEotf == OpenDRT::DisplayEotf::PQ) {
        return kOpenDRTGpuPqTolerance;
    }
    return kOpenDRTGpuTolerance;
}

inline std::uint32_t
openDrtBits(float v)
{
    std::uint32_t u;
    std::memcpy(&u, &v, sizeof(u));
    return u;
}

inline bool
openDrtSameBits(const dctl::float3& a,
                const dctl::float3& b)
{
    return openDrtBits(a.x) == openDrtBits(b.x) && openDrtBits(a.y) == openDrtBits(b.y) && openDrtBits(a.z) == openDrtBits(b.z);
}

// Resets the program now and again on scope exit, since its parameters are shared globals.
struct OpenDrtResetOnExit {
    explicit OpenDrtResetOnExit(const dctl::DctlProgram& p)
        : program(p)
    {
        program.reset();
    }
    ~OpenDrtResetOnExit() { program.reset(); }
    const dctl::DctlProgram& program;
};

// Feeds every control of the settings to the stickshift program.
inline void
setOpenDrtStickshift(const dctl::DctlProgram& p,
                     const OpenDRT::Settings& s)
{
    p.set("in_gamut", static_cast<int>(s.inputGamut));
    p.set("in_oetf", static_cast<int>(s.inputTransferFunction));
    p.set("tn_Lp", s.displayPeakLuminance);
    p.set("tn_gb", s.hdrGreyBoost);
    p.set("pt_hdr", s.hdrPurity);
    p.set("tn_Lg", s.displayGreyLuminance);
    p.set("crv_enable", s.tonescaleOverlay ? 1 : 0);
    p.set("_tn_con", s.contrast);
    p.set("_tn_sh", s.shoulderClip);
    p.set("_tn_toe", s.toe);
    p.set("_tn_off", s.offset);
    p.set("_tn_hcon_enable", s.enableContrastHigh ? 1 : 0);
    p.set("_tn_hcon", s.contrastHigh);
    p.set("_tn_hcon_pv", s.contrastHighPivot);
    p.set("_tn_hcon_st", s.contrastHighStrength);
    p.set("_tn_lcon_enable", s.enableContrastLow ? 1 : 0);
    p.set("_tn_lcon", s.contrastLow);
    p.set("_tn_lcon_w", s.contrastLowWidth);
    p.set("_cwp", static_cast<int>(s.creativeWhite));
    p.set("_cwp_lm", s.creativeWhiteLimit);
    p.set("_rs_sa", s.renderSpaceStrength);
    p.set("_rs_rw", s.renderSpaceWeightR);
    p.set("_rs_bw", s.renderSpaceWeightB);
    p.set("_pt_enable", s.enablePurityCompressHigh ? 1 : 0);
    p.set("_pt_lml", s.purityLimitLow);
    p.set("_pt_lml_r", s.purityLimitLowR);
    p.set("_pt_lml_g", s.purityLimitLowG);
    p.set("_pt_lml_b", s.purityLimitLowB);
    p.set("_pt_lmh", s.purityLimitHigh);
    p.set("_pt_lmh_r", s.purityLimitHighR);
    p.set("_pt_lmh_b", s.purityLimitHighB);
    p.set("_ptl_enable", s.enablePuritySoftclip ? 1 : 0);
    p.set("_ptl_c", s.puritySoftclipC);
    p.set("_ptl_m", s.puritySoftclipM);
    p.set("_ptl_y", s.puritySoftclipY);
    p.set("_ptm_enable", s.enableMidPurity ? 1 : 0);
    p.set("_ptm_low", s.midPurityLow);
    p.set("_ptm_low_rng", s.midPurityLowRange);
    p.set("_ptm_low_st", s.midPurityLowStrength);
    p.set("_ptm_high", s.midPurityHigh);
    p.set("_ptm_high_rng", s.midPurityHighRange);
    p.set("_ptm_high_st", s.midPurityHighStrength);
    p.set("_brl_enable", s.enableBrilliance ? 1 : 0);
    p.set("_brl", s.brilliance);
    p.set("_brl_r", s.brillianceR);
    p.set("_brl_g", s.brillianceG);
    p.set("_brl_b", s.brillianceB);
    p.set("_brl_rng", s.brillianceRange);
    p.set("_brl_st", s.brillianceStrength);
    p.set("_brlp_enable", s.enablePostBrilliance ? 1 : 0);
    p.set("_brlp", s.brilliancePost);
    p.set("_brlp_r", s.postBrillianceR);
    p.set("_brlp_g", s.postBrillianceG);
    p.set("_brlp_b", s.postBrillianceB);
    p.set("_hc_enable", s.enableHueContrast ? 1 : 0);
    p.set("_hc_r", s.hueContrastR);
    p.set("_hc_r_rng", s.hueContrastRRange);
    p.set("_hs_rgb_enable", s.enableHueshiftRgb ? 1 : 0);
    p.set("_hs_r", s.hueshiftR);
    p.set("_hs_r_rng", s.hueshiftRRange);
    p.set("_hs_g", s.hueshiftG);
    p.set("_hs_g_rng", s.hueshiftGRange);
    p.set("_hs_b", s.hueshiftB);
    p.set("_hs_b_rng", s.hueshiftBRange);
    p.set("_hs_cmy_enable", s.enableHueshiftCmy ? 1 : 0);
    p.set("_hs_c", s.hueshiftC);
    p.set("_hs_c_rng", s.hueshiftCRange);
    p.set("_hs_m", s.hueshiftM);
    p.set("_hs_m_rng", s.hueshiftMRange);
    p.set("_hs_y", s.hueshiftY);
    p.set("_hs_y_rng", s.hueshiftYRange);
    p.set("_clamp", s.clamp ? 1 : 0);
    p.set("_tn_su", static_cast<int>(s.surround));
    p.set("_display_gamut", static_cast<int>(s.displayGamut));
    p.set("_eotf", static_cast<int>(s.displayEotf));
}

struct OpenDrtSlider {
    const char* param;
    float OpenDRT::Settings::* field;
};

// Every float control of the stickshift program, by its parameter name.
inline const std::vector<OpenDrtSlider>&
openDrtSliders()
{
    static const std::vector<OpenDrtSlider> sliders = {
        { "tn_Lp", &OpenDRT::Settings::displayPeakLuminance },
        { "tn_gb", &OpenDRT::Settings::hdrGreyBoost },
        { "pt_hdr", &OpenDRT::Settings::hdrPurity },
        { "tn_Lg", &OpenDRT::Settings::displayGreyLuminance },
        { "_tn_con", &OpenDRT::Settings::contrast },
        { "_tn_sh", &OpenDRT::Settings::shoulderClip },
        { "_tn_toe", &OpenDRT::Settings::toe },
        { "_tn_off", &OpenDRT::Settings::offset },
        { "_tn_hcon", &OpenDRT::Settings::contrastHigh },
        { "_tn_hcon_pv", &OpenDRT::Settings::contrastHighPivot },
        { "_tn_hcon_st", &OpenDRT::Settings::contrastHighStrength },
        { "_tn_lcon", &OpenDRT::Settings::contrastLow },
        { "_tn_lcon_w", &OpenDRT::Settings::contrastLowWidth },
        { "_cwp_lm", &OpenDRT::Settings::creativeWhiteLimit },
        { "_rs_sa", &OpenDRT::Settings::renderSpaceStrength },
        { "_rs_rw", &OpenDRT::Settings::renderSpaceWeightR },
        { "_rs_bw", &OpenDRT::Settings::renderSpaceWeightB },
        { "_pt_lml", &OpenDRT::Settings::purityLimitLow },
        { "_pt_lml_r", &OpenDRT::Settings::purityLimitLowR },
        { "_pt_lml_g", &OpenDRT::Settings::purityLimitLowG },
        { "_pt_lml_b", &OpenDRT::Settings::purityLimitLowB },
        { "_pt_lmh", &OpenDRT::Settings::purityLimitHigh },
        { "_pt_lmh_r", &OpenDRT::Settings::purityLimitHighR },
        { "_pt_lmh_b", &OpenDRT::Settings::purityLimitHighB },
        { "_ptl_c", &OpenDRT::Settings::puritySoftclipC },
        { "_ptl_m", &OpenDRT::Settings::puritySoftclipM },
        { "_ptl_y", &OpenDRT::Settings::puritySoftclipY },
        { "_ptm_low", &OpenDRT::Settings::midPurityLow },
        { "_ptm_low_rng", &OpenDRT::Settings::midPurityLowRange },
        { "_ptm_low_st", &OpenDRT::Settings::midPurityLowStrength },
        { "_ptm_high", &OpenDRT::Settings::midPurityHigh },
        { "_ptm_high_rng", &OpenDRT::Settings::midPurityHighRange },
        { "_ptm_high_st", &OpenDRT::Settings::midPurityHighStrength },
        { "_brl", &OpenDRT::Settings::brilliance },
        { "_brl_r", &OpenDRT::Settings::brillianceR },
        { "_brl_g", &OpenDRT::Settings::brillianceG },
        { "_brl_b", &OpenDRT::Settings::brillianceB },
        { "_brl_rng", &OpenDRT::Settings::brillianceRange },
        { "_brl_st", &OpenDRT::Settings::brillianceStrength },
        { "_brlp", &OpenDRT::Settings::brilliancePost },
        { "_brlp_r", &OpenDRT::Settings::postBrillianceR },
        { "_brlp_g", &OpenDRT::Settings::postBrillianceG },
        { "_brlp_b", &OpenDRT::Settings::postBrillianceB },
        { "_hc_r", &OpenDRT::Settings::hueContrastR },
        { "_hc_r_rng", &OpenDRT::Settings::hueContrastRRange },
        { "_hs_r", &OpenDRT::Settings::hueshiftR },
        { "_hs_r_rng", &OpenDRT::Settings::hueshiftRRange },
        { "_hs_g", &OpenDRT::Settings::hueshiftG },
        { "_hs_g_rng", &OpenDRT::Settings::hueshiftGRange },
        { "_hs_b", &OpenDRT::Settings::hueshiftB },
        { "_hs_b_rng", &OpenDRT::Settings::hueshiftBRange },
        { "_hs_c", &OpenDRT::Settings::hueshiftC },
        { "_hs_c_rng", &OpenDRT::Settings::hueshiftCRange },
        { "_hs_m", &OpenDRT::Settings::hueshiftM },
        { "_hs_m_rng", &OpenDRT::Settings::hueshiftMRange },
        { "_hs_y", &OpenDRT::Settings::hueshiftY },
        { "_hs_y_rng", &OpenDRT::Settings::hueshiftYRange },
    };
    return sliders;
}

// Tracks the worst difference between the reference and the port, relative to max(1, |reference|).
struct OpenDrtErrorStats {
    double worstAbsolute = 0.0;
    double worstRelative = 0.0;
    int failures = 0;

    bool check(const ParityTolerance& tolerance,
               float reference,
               float native)
    {
        if (std::isfinite(reference) && std::isfinite(native)) {
            const double d = std::fabs(static_cast<double>(native) - reference);
            worstAbsolute = std::max(worstAbsolute, d);
            worstRelative = std::max(worstRelative, d / std::max(1.0, std::fabs(static_cast<double>(reference))));
        }
        if (tolerance.accepts(reference, native)) {
            return true;
        }
        ++failures;
        return false;
    }
};

// Renders one sample through the port with no overlay, so the position does not matter.
inline dctl::float3
renderOpenDrt(const OpenDRT::Baked& baked,
              const dctl::float3& in)
{
    float rgb[3] = { in.x, in.y, in.z };
    OpenDRT::render(baked, rgb, 0, 0);
    return dctl::make_float3(rgb[0], rgb[1], rgb[2]);
}

inline OpenDRT::Settings
withoutOptionalModules(OpenDRT::Settings s)
{
    s.enableBrilliance = false;
    s.enablePostBrilliance = false;
    s.enablePuritySoftclip = false;
    s.enableMidPurity = false;
    s.enableHueContrast = false;
    s.enableHueshiftRgb = false;
    s.enableHueshiftCmy = false;
    return s;
}

// The encodings' slopes are unbounded at zero, so a difference too small to see in display light
// grows without limit in code values near black. Both sides are compared after decoding.
inline dctl::float3
toDisplayLight(OpenDRT::DisplayEotf eotf,
               const dctl::float3& code)
{
    const dctl::OpenDrtHelpers& h = dctl::openDrtStickshiftHelpers();
    switch (eotf) {
    case OpenDRT::DisplayEotf::Linear:
        return code;
    case OpenDRT::DisplayEotf::PQ:
        return h.eotfPq(code, 0);
    case OpenDRT::DisplayEotf::HLG:
        return h.eotfHlg(code, 0);
    default: {
        const float p = 2.0f + static_cast<float>(static_cast<int>(eotf)) * 0.2f;
        auto decode = [p](float v) { return v <= 0.0f ? v : std::pow(v, p); };
        return dctl::make_float3(decode(code.x), decode(code.y), decode(code.z));
    }
    }
}

// Renders every sample through both sides and reports up to five failures.
inline void
expectOpenDrtMatches(const OpenDRT::Settings& s,
                     const std::vector<dctl::float3>& samples,
                     const ParityTolerance& tolerance,
                     OpenDrtErrorStats& stats,
                     const std::string& label)
{
    const dctl::DctlProgram& stick = dctl::openDrtStickshiftProgram();
    setOpenDrtStickshift(stick, s);
    const OpenDRT::Baked baked = OpenDRT::bake(s);
    for (const dctl::float3& in : samples) {
        const dctl::float3 want = toDisplayLight(s.displayEotf, stick.evaluate(in));
        const dctl::float3 got = toDisplayLight(s.displayEotf, renderOpenDrt(baked, in));
        const float w[3] = { want.x, want.y, want.z };
        const float g[3] = { got.x, got.y, got.z };
        for (int k = 0; k < 3; ++k) {
            if (!stats.check(tolerance, w[k], g[k]) && stats.failures <= 5) {
                ADD_FAILURE() << label << " in (" << in.x << ", " << in.y << ", " << in.z << ") channel " << k << " reference " << w[k] << " port " << g[k];
            }
        }
    }
}

NATRON_NAMESPACE_EXIT

#endif // NATRON_TESTS_DCTL_OPENDRTPARITY_H
