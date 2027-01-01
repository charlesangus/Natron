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

/*
 * Ported from open-display-transform by Jed Smith (https://github.com/jedypod/open-display-transform),
 * pinned at d6e81ea69be2bea68ad93fc08bf4b711d1460395: the chromaticities, matrix maths and
 * gamut conversion semantics of utilities/GamutConvertFull.dctl and utilities/GamutConvert.dctl,
 * and the log curves of utilities/LogConvert.dctl. open-display-transform is distributed under
 * the GNU GPL, version 3, and so is this port: GPL-3.0.
 */

#ifndef Engine_Nodes_Color_CameraColour_h
#define Engine_Nodes_Color_CameraColour_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

NATRON_NAMESPACE_ENTER

/**
 * @brief Camera gamuts and log curves. Matrices are derived from chromaticities in double; the
 * curves are float, operation for operation as upstream, so that they track the DCTL's rounding.
 * Ids are stable: node choice options and the generated OCIO config use them as is. A Mat3 is
 * row-major: out = m·in. The GPU twin is Engine/Gpu/Kernels/cameracolour.slang; keep both in step.
 **/
namespace CameraColour {
using Mat3 = std::array<std::array<double, 3>, 3>;
using Mat3f = std::array<std::array<float, 3>, 3>;

struct Xy {
    double x;
    double y;
};

struct Chromaticities {
    Xy r;
    Xy g;
    Xy b;
    Xy w;
};

enum class White {
    ACES,
    D60,
    D65,
    DCI,
    E,
};

Xy whitePoint(White white);

// The XYZ of a chromaticity at Y = 1.
std::array<double, 3> xyToXyz(const Xy& xy);

// Menu order: the union of the two upstream menus, then the gamuts GamutConvertFull defines but
// leaves out of its menu. BdGamut, whose source cannot be identified, is library-only.
enum class Gamut {
    XYZ,
    XYZD65,
    ACES2065_1,
    ACEScg,
    P3D65,
    Rec2020,
    Rec709,
    ArriWideGamut3,
    ArriWideGamut4,
    RedWideGamutRGB,
    SonySGamut3,
    SonySGamut3Cine,
    PanasonicVGamut,
    FujifilmFGamutC,
    BlackmagicWideGamut,
    FilmlightEGamut,
    FilmlightEGamut2,
    DaVinciWideGamut,
    CanonCinemaGamut,
    DjiDGamut,
    GoProProtuneNative,
    AdobeRGB,
    P3D60,
    P3DCI,
    BdGamut,
};

constexpr int kGamutCount = static_cast<int>(Gamut::BdGamut) + 1;
constexpr int kMenuGamutCount = static_cast<int>(Gamut::BdGamut);

struct GamutInfo {
    Gamut gamut;
    const char* id;
    const char* label;
    // False for the two XYZ entries, which have no chromaticities.
    bool isRgb;
    Chromaticities chromaticities;
};

const GamutInfo& gamutInfo(Gamut gamut);
// False, leaving *gamut alone, for an unknown id.
bool gamutFromId(const std::string& id, Gamut* gamut);

enum class Adaptation {
    CAT02,
    Bradford,
    None,
};

constexpr int kAdaptationCount = static_cast<int>(Adaptation::None) + 1;

struct AdaptationInfo {
    Adaptation adaptation;
    const char* id;
    const char* label;
};

const AdaptationInfo& adaptationInfo(Adaptation adaptation);
bool adaptationFromId(const std::string& id, Adaptation* adaptation);

Mat3 identity();
Mat3 multiply(const Mat3& a, const Mat3& b);
std::array<double, 3> matVec(const Mat3& m, const std::array<double, 3>& v);
// The identity for a singular matrix, as upstream's inv().
Mat3 inverse(const Mat3& m);

// RP 177 normalised primaries matrix: RGB to XYZ at the gamut's own white.
Mat3 npm(const Chromaticities& chromaticities);

// Von Kries adaptation of XYZ from white ws to white wd; the identity for equal whites or None.
Mat3 cat(const Xy& ws, const Xy& wd, Adaptation adaptation);

// src RGB to dst RGB through XYZ, adapting between the two whites.
Mat3 rgbToRgb(const Chromaticities& src, const Chromaticities& dst, Adaptation adaptation);

// RGB to XYZ, adapted from the gamut's white to wd.
Mat3 rgbToXyzAdapted(const Chromaticities& chromaticities, const Xy& wd, Adaptation adaptation);

/**
 * @brief The in-to-out matrix. In equal to out is the identity, even with invert. With CAT02 or
 * Bradford, as GamutConvertFull: XYZ is not adapted, XYZ D65 is XYZ adapted to D65, and XYZ to
 * XYZ D65 (where upstream reads uninitialised data) is the identity. With None, as GamutConvert:
 * each side goes through XYZ D65, with gamuts whose white is not D65 adapted to it by CAT02 and
 * XYZ D65 the same as XYZ. Invert returns the inverse.
 **/
Mat3 gamutConvertMatrix(Gamut in, Gamut out, Adaptation adaptation, bool invert);

Mat3f toFloat(const Mat3& m);

// The same sums, in the same order, as upstream's vdot().
inline void
applyMatrix(const Mat3f& m,
            float rgb[3])
{
    const float r = rgb[0];
    const float g = rgb[1];
    const float b = rgb[2];

    rgb[0] = m[0][0] * r + m[0][1] * g + m[0][2] * b;
    rgb[1] = m[1][0] * r + m[1][1] * g + m[1][2] * b;
    rgb[2] = m[2][0] * r + m[2][1] * g + m[2][2] * b;
}

enum class Curve {
    ACEScc,
    ACEScct,
    ArriLogC3,
    ArriLogC4,
    BlackmagicFilmGen5,
    CanonCLog2,
    CanonCLog3,
    DjiDLog,
    FujifilmFLog,
    FujifilmFLog2,
    GoProProtune,
    LeicaLLog,
    NikonNLog,
    PanasonicVLog,
    RedLog3G10,
    SonySLog2,
    SonySLog3,
    DaVinciIntermediate,
    FilmlightTLog,
    KodakCineon,
};

constexpr int kCurveCount = static_cast<int>(Curve::KodakCineon) + 1;

struct CurveInfo {
    Curve curve;
    const char* id;
    const char* label;
    // The document upstream cites for the curve.
    const char* source;
};

const CurveInfo& curveInfo(Curve curve);
bool curveFromId(const std::string& id, Curve* curve);

using CurveFn = float (*)(float);

// Linear to log.
float encode(Curve curve, float x);
// Log to linear.
float decode(Curve curve, float x);
CurveFn encoder(Curve curve);
CurveFn decoder(Curve curve);

enum class DisplayEncoding {
    Power,
    PQ,
    HLG,
};

/**
 * @brief Display light to code values, the inverse EOTF, in place. Power raises each channel to
 * 1/power and passes values at or below zero through. PQ (ST 2084) takes 1.0 as 10000 nits. HLG
 * (BT.2100) takes 1.0 as a 1000-nit display peak and removes the system gamma of 1.2 first.
 * The float operations are open-display-transform's, as the curves above.
 **/
void encodeDisplay(DisplayEncoding encoding, float rgb[3], float power = 2.4f);
} // namespace CameraColour

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Color_CameraColour_h
