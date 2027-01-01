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

// Included inside a reference program's namespace, after OpenDRT.dctl, so each program exports
// the helpers it compiled.

inline float3x3
openDrtInToXyz(int inGamut)
{
    switch (inGamut) {
    case 0:
        return identity();
    case 1:
        return matrix_ap0_to_xyz;
    case 2:
        return matrix_ap1_to_xyz;
    case 3:
        return matrix_p3d65_to_xyz;
    case 4:
        return matrix_rec2020_to_xyz;
    case 5:
        return matrix_rec709_to_xyz;
    case 6:
        return matrix_arriwg3_to_xyz;
    case 7:
        return matrix_arriwg4_to_xyz;
    case 8:
        return matrix_redwg_to_xyz;
    case 9:
        return matrix_sonysgamut3_to_xyz;
    case 10:
        return matrix_sonysgamut3cine_to_xyz;
    case 11:
        return matrix_vgamut_to_xyz;
    case 12:
        return matrix_egamut_to_xyz;
    case 13:
        return matrix_egamut2_to_xyz;
    case 14:
        return matrix_davinciwg_to_xyz;
    default:
        throw std::out_of_range("OpenDRT has no input gamut " + std::to_string(inGamut));
    }
}

inline double
openDrtElement(const float3& row, int c)
{
    switch (c) {
    case 0:
        return row.x;
    case 1:
        return row.y;
    default:
        return row.z;
    }
}

inline ::dctl::OpenDrtMat3
openDrtInputToP3(int inGamut)
{
    const float3x3 a = matrix_xyz_to_p3d65;
    const float3x3 b = openDrtInToXyz(inGamut);
    const float3 aRows[3] = { a.x, a.y, a.z };
    const float3 bRows[3] = { b.x, b.y, b.z };
    ::dctl::OpenDrtMat3 m {};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            m[r][c] = openDrtElement(aRows[r], 0) * openDrtElement(bRows[0], c) + openDrtElement(aRows[r], 1) * openDrtElement(bRows[1], c) + openDrtElement(aRows[r], 2) * openDrtElement(bRows[2], c);
        }
    }
    return m;
}

inline float3
openDrtLinearize(float3 rgb, int tf)
{
    return linearize(rgb, tf);
}

inline float3
openDrtEotfPq(float3 rgb, int inverse)
{
    return eotf_pq(rgb, inverse);
}

inline float3
openDrtEotfHlg(float3 rgb, int inverse)
{
    return eotf_hlg(rgb, inverse);
}

inline float
openDrtCompressHyperbolicPower(float x, float s, float p)
{
    return compress_hyperbolic_power(x, s, p);
}

inline float
openDrtCompressToeQuadratic(float x, float toe, int inv)
{
    return compress_toe_quadratic(x, toe, inv);
}

inline float
openDrtCompressToeCubic(float x, float m, float w, int inv)
{
    return compress_toe_cubic(x, m, w, inv);
}

inline float
openDrtContrastHigh(float x, float p, float pv, float pvLx, int inv)
{
    return contrast_high(x, p, pv, pvLx, inv);
}

inline float
openDrtSoftplus(float x, float s)
{
    return softplus(x, s);
}

inline float
openDrtSoftplusConstraint(float x, float s, float x0, float y0)
{
    return softplus_constraint(x, s, x0, y0);
}

inline float3
openDrtDisplayGamutWhitepoint(float3 rgb, float tsn, float cwpLm, int displayGamut, int cwp)
{
    return display_gamut_whitepoint(rgb, tsn, cwpLm, displayGamut, cwp);
}

inline const ::dctl::OpenDrtHelpers&
openDrtExportedHelpers()
{
    static const ::dctl::OpenDrtHelpers helpers {
        &openDrtInputToP3,
        &openDrtLinearize,
        &openDrtEotfPq,
        &openDrtEotfHlg,
        &openDrtCompressHyperbolicPower,
        &openDrtCompressToeQuadratic,
        &openDrtCompressToeCubic,
        &openDrtContrastHigh,
        &openDrtSoftplus,
        &openDrtSoftplusConstraint,
        &openDrtDisplayGamutWhitepoint,
    };
    return helpers;
}
