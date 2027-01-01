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

#include <stdexcept>
#include <string>

#include "OpenDRTReference.h"

namespace RefOpenDRTStickshift {
using namespace dctl;
DCTL_COMBO_ENUMERATORS(in_gamut, i_xyz, i_ap0, i_ap1, i_p3d65, i_rec2020, i_rec709, i_awg3, i_awg4, i_rwg, i_sgamut3,
                       i_sgamut3cine, i_vgamut, i_egamut, i_egamut2, i_davinciwg)
DCTL_COMBO_ENUMERATORS(in_oetf, ioetf_linear, ioetf_davinci_intermediate, ioetf_filmlight_tlog, ioetf_acescct,
                       ioetf_arri_logc3, ioetf_arri_logc4, ioetf_redlog3g10, ioetf_panasonic_vlog, ioetf_sony_slog3,
                       ioetf_fuji_flog)
DCTL_COMBO_ENUMERATORS(look_preset, look0, look1, look2, look3, look4, look5, look6)
DCTL_COMBO_ENUMERATORS(tonescale_preset, tsprst0, tsprst1, tsprst2, tsprst3, tsprst4, tsprst5, tsprst6, tsprst7,
                       tsprst8, tsprst9, tsprst10, tsprst11, tsprst12, tsprst13)
DCTL_COMBO_ENUMERATORS(display_encoding_preset, rec1886, srgb, displayp3, p3d60, p3dci, xyz, rec2100pq, rec2100hlg,
                       dolbypq)
// The file's own preset-mode _cwp declaration is the one compiled, but the transform reads it
// with the commented declaration's meaning.
DCTL_COMBO_ENUMERATORS(_cwp, _cwp0, _cwp1, _cwp2, _cwp3, _cwp4, _cwp5)
DCTL_COMBO_ENUMERATORS(_tn_su, _Dark, _Dim, _Bright)
DCTL_COMBO_ENUMERATORS(_display_gamut, Rec709, P3D65, Rec2020, P3D60, P3DCI, XYZ)
DCTL_COMBO_ENUMERATORS(_eotf, eotf0, eotf1, eotf2, eotf3, eotf4, eotf5)

// The commented-out declarations of OpenDRT.dctl, verbatim, less _cwp and _cwp_lm, which the
// file declares in preset mode as well.
// clang-format off
DEFINE_UI_PARAMS(_tn_con, Contrast, DCTLUI_SLIDER_FLOAT, 1.66, 1.0, 2.0, 0.01)
DEFINE_UI_PARAMS(_tn_sh, Shoulder Clip, DCTLUI_SLIDER_FLOAT, 0.5, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_tn_toe, Toe, DCTLUI_SLIDER_FLOAT, 0.003, 0.0, 0.1, 0.001)
DEFINE_UI_PARAMS(_tn_off, Offset, DCTLUI_SLIDER_FLOAT, 0.005, 0.0, 0.02, 0.0002)
DEFINE_UI_PARAMS(_tn_hcon_enable, Enable Contrast High, DCTLUI_CHECK_BOX, 1)
DEFINE_UI_PARAMS(_tn_hcon, Contrast High, DCTLUI_SLIDER_FLOAT, 0.0, -1.0, 1.0, 0.02)
DEFINE_UI_PARAMS(_tn_hcon_pv, Contrast High Pivot, DCTLUI_SLIDER_FLOAT, 1.0, 0.0, 4.0, 0.04)
DEFINE_UI_PARAMS(_tn_hcon_st, Contrast High Strength, DCTLUI_SLIDER_FLOAT, 4.0, 0.0, 4.0, 0.04)
DEFINE_UI_PARAMS(_tn_lcon_enable, Enable Contrast Low, DCTLUI_CHECK_BOX, 1)
DEFINE_UI_PARAMS(_tn_lcon, Contrast Low, DCTLUI_SLIDER_FLOAT, 0.0, 0.0, 3.0, 0.03)
DEFINE_UI_PARAMS(_tn_lcon_w, Contrast Low Width, DCTLUI_SLIDER_FLOAT, 0.5, 0.0, 2.0, 0.02)
DEFINE_UI_PARAMS(_rs_sa, Render Space Strength, DCTLUI_SLIDER_FLOAT, 0.35, 0.0, 0.6, 0.006)
DEFINE_UI_PARAMS(_rs_rw, Render Space Weight R, DCTLUI_SLIDER_FLOAT, 0.25, 0.0, 0.8, 0.008)
DEFINE_UI_PARAMS(_rs_bw, Render Space Weight B, DCTLUI_SLIDER_FLOAT, 0.55, 0.0, 0.8, 0.008)
DEFINE_UI_PARAMS(_pt_enable, Enable Purity Compress High, DCTLUI_CHECK_BOX, 1)
DEFINE_UI_PARAMS(_pt_lml, Purity Limit Low, DCTLUI_SLIDER_FLOAT, 0.25, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_pt_lml_r, Purity Limit Low R, DCTLUI_SLIDER_FLOAT, 0.5, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_pt_lml_g, Purity Limit Low G, DCTLUI_SLIDER_FLOAT, 0.0, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_pt_lml_b, Purity Limit Low B, DCTLUI_SLIDER_FLOAT, 0.1, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_pt_lmh, Purity Limit High, DCTLUI_SLIDER_FLOAT, 0.25, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_pt_lmh_r, Purity Limit High R, DCTLUI_SLIDER_FLOAT, 0.5, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_pt_lmh_b, Purity Limit High B, DCTLUI_SLIDER_FLOAT, 0.0, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_ptl_enable, Enable Purity Softclip, DCTLUI_CHECK_BOX, 1)
DEFINE_UI_PARAMS(_ptl_c, Purity Softclip C, DCTLUI_SLIDER_FLOAT, 0.06, 0.0, 0.25, 0.0025)
DEFINE_UI_PARAMS(_ptl_m, Purity Softclip M, DCTLUI_SLIDER_FLOAT, 0.08, 0.0, 0.25, 0.0025)
DEFINE_UI_PARAMS(_ptl_y, Purity Softclip Y, DCTLUI_SLIDER_FLOAT, 0.06, 0.0, 0.25, 0.0025)
DEFINE_UI_PARAMS(_ptm_enable, Enable Mid Purity, DCTLUI_CHECK_BOX, 1)
DEFINE_UI_PARAMS(_ptm_low, Mid Purity Low, DCTLUI_SLIDER_FLOAT, 0.4, 0.0, 2.0, 0.02)
DEFINE_UI_PARAMS(_ptm_low_rng, Mid Purity Low Range, DCTLUI_SLIDER_FLOAT, 0.25, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_ptm_low_st, Mid Purity Low Strength, DCTLUI_SLIDER_FLOAT, 0.5, 0.1, 1.0, 0.01)
DEFINE_UI_PARAMS(_ptm_high, Mid Purity High, DCTLUI_SLIDER_FLOAT, -0.8, -0.9, 0.0, 0.01)
DEFINE_UI_PARAMS(_ptm_high_rng, Mid Purity High Range, DCTLUI_SLIDER_FLOAT, 0.35, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_ptm_high_st, Mid Purity High Strength, DCTLUI_SLIDER_FLOAT, 0.4, 0.1, 1.0, 0.01)
DEFINE_UI_PARAMS(_brl_enable, Enable Brilliance, DCTLUI_CHECK_BOX, 1)
DEFINE_UI_PARAMS(_brl, Brilliance, DCTLUI_SLIDER_FLOAT, 0.0, -6.0, 2.0, 0.08)
DEFINE_UI_PARAMS(_brl_r, Brilliance R, DCTLUI_SLIDER_FLOAT, -2.5, -6.0, 2.0, 0.08)
DEFINE_UI_PARAMS(_brl_g, Brilliance G, DCTLUI_SLIDER_FLOAT, -1.5, -6.0, 2.0, 0.08)
DEFINE_UI_PARAMS(_brl_b, Brilliance B, DCTLUI_SLIDER_FLOAT, -1.5, -6.0, 2.0, 0.08)
DEFINE_UI_PARAMS(_brl_rng, Brilliance Range, DCTLUI_SLIDER_FLOAT, 0.5, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_brl_st, Brilliance Strength, DCTLUI_SLIDER_FLOAT, 0.35, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_brlp_enable, Enable Post Brilliance, DCTLUI_CHECK_BOX, 1)
DEFINE_UI_PARAMS(_brlp, Brilliance Post, DCTLUI_SLIDER_FLOAT, -0.5, -1.0, 0.0, 0.01)
DEFINE_UI_PARAMS(_brlp_r, Post Brilliance R, DCTLUI_SLIDER_FLOAT, -1.25, -3.0, 0.0, 0.03)
DEFINE_UI_PARAMS(_brlp_g, Post Brilliance G, DCTLUI_SLIDER_FLOAT, -1.25, -3.0, 0.0, 0.03)
DEFINE_UI_PARAMS(_brlp_b, Post Brilliance B, DCTLUI_SLIDER_FLOAT, -0.25, -3.0, 0.0, 0.03)
DEFINE_UI_PARAMS(_hc_enable, Enable Hue Contrast, DCTLUI_CHECK_BOX, 1)
DEFINE_UI_PARAMS(_hc_r, Hue Contrast R, DCTLUI_SLIDER_FLOAT, 1.0, 0.0, 2.0, 0.02)
DEFINE_UI_PARAMS(_hc_r_rng, Hue Contrast R Range, DCTLUI_SLIDER_FLOAT, 0.3, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_hs_rgb_enable, Enable Hueshift RGB, DCTLUI_CHECK_BOX, 1)
DEFINE_UI_PARAMS(_hs_r, Hueshift R, DCTLUI_SLIDER_FLOAT, 0.6, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_hs_r_rng, Hueshift R Range, DCTLUI_SLIDER_FLOAT, 0.6, 0.0, 2.0, 0.02)
DEFINE_UI_PARAMS(_hs_g, Hueshift G, DCTLUI_SLIDER_FLOAT, 0.35, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_hs_g_rng, Hueshift G Range, DCTLUI_SLIDER_FLOAT, 1.0, 0.0, 2.0, 0.02)
DEFINE_UI_PARAMS(_hs_b, Hueshift B, DCTLUI_SLIDER_FLOAT, 0.66, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_hs_b_rng, Hueshift B Range, DCTLUI_SLIDER_FLOAT, 1.0, 0.0, 4.0, 0.02)
DEFINE_UI_PARAMS(_hs_cmy_enable, Enable Hueshift CMY, DCTLUI_CHECK_BOX, 1)
DEFINE_UI_PARAMS(_hs_c, Hueshift C, DCTLUI_SLIDER_FLOAT, 0.25, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_hs_c_rng, Hueshift C Range, DCTLUI_SLIDER_FLOAT, 1.0, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_hs_m, Hueshift M, DCTLUI_SLIDER_FLOAT, 0.0, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_hs_m_rng, Hueshift M Range, DCTLUI_SLIDER_FLOAT, 1.0, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_hs_y, Hueshift Y, DCTLUI_SLIDER_FLOAT, 0.0, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_hs_y_rng, Hueshift Y Range, DCTLUI_SLIDER_FLOAT, 1.0, 0.0, 1.0, 0.01)
DEFINE_UI_PARAMS(_clamp, Clamp, DCTLUI_CHECK_BOX, 1)
DEFINE_UI_PARAMS(_tn_su, Surround, DCTLUI_COMBO_BOX, 1, {_Dark, _Dim, _Bright}, {Dark, Dim, Bright})
DEFINE_UI_PARAMS(_display_gamut, Display Gamut, DCTLUI_COMBO_BOX, 0, {Rec709, P3D65, Rec2020, P3D60, P3DCI, XYZ}, {Rec.709, P3-D65, Rec.2020 (P3 Limited), P3-D60, P3-DCI, XYZ})
DEFINE_UI_PARAMS(_eotf, Display EOTF, DCTLUI_COMBO_BOX, 2, {eotf0, eotf1, eotf2, eotf3, eotf4, eotf5}, {Linear, 2.2 Power sRGB Display, 2.4 Power Rec.1886, 2.6 Power DCI, ST 2084 PQ, HLG})
// clang-format on

#define INIT_PARAMS
#include "upstream/open-display-transform/display-transforms/opendrt/OpenDRT.dctl"
#undef INIT_PARAMS
#include "OpenDRTReferenceExports.inc"
} // namespace RefOpenDRTStickshift

namespace dctl {

namespace {

    int
    comboCount(const char* spelling)
    {
        return static_cast<int>(splitEnumeratorSpelling(spelling).size());
    }

    bool
    inRange(int value, int count)
    {
        return value >= 0 && value < count;
    }

    std::vector<ParamBinding>
    stickshiftParams()
    {
        std::vector<ParamBinding> params = dctlTranslationUnitParams();
        for (ParamBinding& b : params) {
            if (std::string(b.name) == "_cwp") {
                b.defaultValue = RefOpenDRTStickshift::_cwp2;
            }
        }
        return params;
    }

} // namespace

const DctlProgram&
openDrtStickshiftProgram()
{
    using namespace RefOpenDRTStickshift;
    const int gamuts = comboCount(in_gamutDctlComboSpelling_);
    const int oetfs = comboCount(in_oetfDctlComboSpelling_);
    const int whites = comboCount(_cwpDctlComboSpelling_);
    const int surrounds = comboCount(_tn_suDctlComboSpelling_);
    const int displayGamuts = comboCount(_display_gamutDctlComboSpelling_);
    const int eotfs = comboCount(_eotfDctlComboSpelling_);
    static const DctlProgram program = [&] {
        DctlProgram p(
            "OpenDRTStickshift",
            stickshiftParams(),
            &RefOpenDRTStickshift::transform,
            { { "in_gamut", splitEnumeratorSpelling(in_gamutDctlComboSpelling_) },
              { "in_oetf", splitEnumeratorSpelling(in_oetfDctlComboSpelling_) },
              { "look_preset", splitEnumeratorSpelling(look_presetDctlComboSpelling_) },
              { "tonescale_preset", splitEnumeratorSpelling(tonescale_presetDctlComboSpelling_) },
              { "_cwp", splitEnumeratorSpelling(_cwpDctlComboSpelling_) },
              { "display_encoding_preset", splitEnumeratorSpelling(display_encoding_presetDctlComboSpelling_) },
              { "_tn_su", splitEnumeratorSpelling(_tn_suDctlComboSpelling_) },
              { "_display_gamut", splitEnumeratorSpelling(_display_gamutDctlComboSpelling_) },
              { "_eotf", splitEnumeratorSpelling(_eotfDctlComboSpelling_) } },
            [=] {
                return inRange(in_gamut, gamuts) && inRange(in_oetf, oetfs) && inRange(_cwp, whites) && inRange(_tn_su, surrounds) && inRange(_display_gamut, displayGamuts) && inRange(_eotf, eotfs);
            });
        // The globals start at the file's preset-mode _cwp default until the first reset.
        p.reset();
        return p;
    }();
    return program;
}

const OpenDrtHelpers&
openDrtStickshiftHelpers()
{
    return RefOpenDRTStickshift::openDrtExportedHelpers();
}

} // namespace dctl
