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

#ifndef NATRON_TESTS_DCTL_OPENDRTREFERENCE_H
#define NATRON_TESTS_DCTL_OPENDRTREFERENCE_H

#include <array>
#include <vector>

#include "DctlReference.h"

namespace dctl {

constexpr const char* kOpenDrtDctl = "display-transforms/opendrt/OpenDRT.dctl";

// display-transforms/opendrt/OpenDRT.dctl as shipped: the look, tonescale, creative white and
// display encoding presets drive every internal parameter. Params: in_gamut, in_oetf, tn_Lp,
// tn_gb, pt_hdr, tn_Lg, crv_enable, look_preset, tonescale_preset, _cwp, _cwp_lm,
// display_encoding_preset. look_preset 7 (Base) is supported although its combo entry is
// commented out upstream, because the transform still defines that branch.
const DctlProgram& openDrtProgram();

// The same file with every commented-out parameter declared and INIT_PARAMS defined, so the
// parameters drive the transform directly. Its _cwp counts D93..D50 from 0 and defaults to D65
// (2), as the commented declaration does; the preset-mode declaration it reuses defaults to 0.
const DctlProgram& openDrtStickshiftProgram();

using OpenDrtMat3 = std::array<std::array<double, 3>, 3>;

// The DCTL's own functions, compiled in one of the two programs.
struct OpenDrtHelpers {
    // matrix_xyz_to_p3d65 * in_to_xyz for an in_gamut index, multiplied in double from the
    // DCTL's float matrices. Throws std::out_of_range for an unknown index.
    OpenDrtMat3 (*inputToP3)(int inGamut);
    float3 (*linearize)(float3 rgb, int tf);
    float3 (*eotfPq)(float3 rgb, int inverse);
    float3 (*eotfHlg)(float3 rgb, int inverse);
    float (*compressHyperbolicPower)(float x, float s, float p);
    float (*compressToeQuadratic)(float x, float toe, int inv);
    float (*compressToeCubic)(float x, float m, float w, int inv);
    float (*contrastHigh)(float x, float p, float pv, float pvLx, int inv);
    float (*softplus)(float x, float s);
    float (*softplusConstraint)(float x, float s, float x0, float y0);
    float3 (*displayGamutWhitepoint)(float3 rgb, float tsn, float cwpLm, int displayGamut, int cwp);
};

const OpenDrtHelpers& openDrtHelpers();
const OpenDrtHelpers& openDrtStickshiftHelpers();

// syntheticSamples() plus a hue ring: 36 hues, 10 degrees apart, at 4 purities and 5 exposures.
std::vector<float3> openDrtSamples();

} // namespace dctl

#endif // NATRON_TESTS_DCTL_OPENDRTREFERENCE_H
