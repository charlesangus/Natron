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

#include "CameraColour.h"

#include <cmath>

NATRON_NAMESPACE_ENTER

namespace CameraColour {
namespace {
    constexpr Xy kWhiteACES = { 0.32168, 0.33767 };
    constexpr Xy kWhiteD60 = { 0.321626, 0.337737 };
    constexpr Xy kWhiteD65 = { 0.3127, 0.329 };
    constexpr Xy kWhiteDCI = { 0.314, 0.351 };
    constexpr Xy kWhiteE = { 0.333333, 0.333333 };

    constexpr Chromaticities kNoChromaticities = { { 0., 0. }, { 0., 0. }, { 0., 0. }, { 0., 0. } };

    constexpr Chromaticities
    chr(double rx,
        double ry,
        double gx,
        double gy,
        double bx,
        double by,
        Xy w)
    {
        return Chromaticities { { rx, ry }, { gx, gy }, { bx, by }, w };
    }

    const GamutInfo kGamuts[kGamutCount] = {
        { Gamut::XYZ, "xyz", "XYZ", false, kNoChromaticities },
        { Gamut::XYZD65, "xyz_d65", "XYZ D65", false, kNoChromaticities },
        { Gamut::ACES2065_1, "ap0", "ACES 2065-1", true, chr(0.7347, 0.2653, 0.0, 1.0, 0.0001, -0.077, kWhiteACES) },
        { Gamut::ACEScg, "ap1", "ACEScg", true, chr(0.713, 0.293, 0.165, 0.83, 0.128, 0.044, kWhiteACES) },
        { Gamut::P3D65, "p3d65", "P3D65", true, chr(0.68, 0.32, 0.265, 0.69, 0.15, 0.06, kWhiteD65) },
        { Gamut::Rec2020, "rec2020", "Rec.2020", true, chr(0.708, 0.292, 0.17, 0.797, 0.131, 0.046, kWhiteD65) },
        { Gamut::Rec709, "rec709", "Rec.709", true, chr(0.64, 0.33, 0.3, 0.6, 0.15, 0.06, kWhiteD65) },
        { Gamut::ArriWideGamut3, "awg3", "Arri Wide Gamut 3", true, chr(0.684, 0.313, 0.221, 0.848, 0.0861, -0.102, kWhiteD65) },
        { Gamut::ArriWideGamut4, "awg4", "Arri Wide Gamut 4", true, chr(0.7347, 0.2653, 0.1424, 0.8576, 0.0991, -0.0308, kWhiteD65) },
        { Gamut::RedWideGamutRGB, "rwg", "Red Wide Gamut RGB", true, chr(0.780308, 0.304253, 0.121595, 1.493994, 0.095612, -0.084589, kWhiteD65) },
        { Gamut::SonySGamut3, "sgamut3", "Sony SGamut3", true, chr(0.73, 0.28, 0.14, 0.855, 0.1, -0.05, kWhiteD65) },
        { Gamut::SonySGamut3Cine, "sgamut3cine", "Sony SGamut3Cine", true, chr(0.766, 0.275, 0.225, 0.8, 0.089, -0.087, kWhiteD65) },
        { Gamut::PanasonicVGamut, "vgamut", "Panasonic V-Gamut", true, chr(0.73, 0.28, 0.165, 0.84, 0.1, -0.03, kWhiteD65) },
        { Gamut::FujifilmFGamutC, "fgamutc", "Fujifilm F-GamutC", true, chr(0.7347, 0.2653, 0.0263, 0.9737, 0.1173, -0.0224, kWhiteD65) },
        { Gamut::BlackmagicWideGamut, "bmdwg", "Blackmagic Wide Gamut", true, chr(0.7177215, 0.3171181, 0.228041, 0.861569, 0.1005841, -0.0820452, kWhiteD65) },
        { Gamut::FilmlightEGamut, "egamut", "Filmlight E-Gamut", true, chr(0.8, 0.3177, 0.18, 0.9, 0.065, -0.0805, kWhiteD65) },
        { Gamut::FilmlightEGamut2, "egamut2", "Filmlight E-Gamut2", true, chr(0.83, 0.31, 0.15, 0.95, 0.065, -0.0805, kWhiteD65) },
        { Gamut::DaVinciWideGamut, "davinciwg", "DaVinci Wide Gamut", true, chr(0.8, 0.313, 0.1682, 0.9877, 0.079, -0.1155, kWhiteD65) },
        { Gamut::CanonCinemaGamut, "cgamut", "Canon Cinema Gamut", true, chr(0.74, 0.27, 0.17, 1.14, 0.08, -0.1, kWhiteD65) },
        { Gamut::DjiDGamut, "dgamut", "DJI D-Gamut", true, chr(0.71, 0.31, 0.21, 0.88, 0.09, -0.08, kWhiteD65) },
        { Gamut::GoProProtuneNative, "protune", "GoPro Protune Native", true, chr(0.69848046, 0.19302645, 0.32955538, 1.02459662, 0.10844263, -0.03467857, kWhiteD65) },
        { Gamut::AdobeRGB, "adobergb", "Adobe RGB", true, chr(0.64, 0.33, 0.21, 0.71, 0.15, 0.06, kWhiteD65) },
        { Gamut::P3D60, "p3d60", "P3D60", true, chr(0.68, 0.32, 0.265, 0.69, 0.15, 0.06, kWhiteD60) },
        { Gamut::P3DCI, "p3dci", "P3DCI", true, chr(0.68, 0.32, 0.265, 0.69, 0.15, 0.06, kWhiteDCI) },
        { Gamut::BdGamut, "bdgamut", "bdgamut", true, chr(0.8150, 0.3167, 0.2036, 0.8500, 0.0517, -0.1026, kWhiteD65) },
    };

    const AdaptationInfo kAdaptations[kAdaptationCount] = {
        { Adaptation::CAT02, "cat02", "CAT02" },
        { Adaptation::Bradford, "bradford", "Bradford" },
        { Adaptation::None, "none", "None" },
    };

    const CurveInfo kCurves[kCurveCount] = {
        { Curve::ACEScc, "acescc", "ACEScc", "S-2014-003: ACEScc - A Quasi-Logarithmic Encoding of ACES Data for use within Color Grading Systems" },
        { Curve::ACEScct, "acescct", "ACEScct", "S-2016-001: ACEScct - A Quasi-Logarithmic Encoding of ACES Data for use within Color Grading Systems" },
        { Curve::ArriLogC3, "arri_logc3", "Arri LogC3", "ARRI, ALEXA Log C Curve - Usage in VFX (2017), EI 800" },
        { Curve::ArriLogC4, "arri_logc4", "Arri LogC4", "ARRI, ARRI LogC4 Logarithmic Color Space Specification (2022)" },
        { Curve::BlackmagicFilmGen5, "blackmagic_filmgen5", "Blackmagic Film Gen5", "Blackmagic Design, Blackmagic Generation 5 Color Science Technical Reference (Blackmagic RAW SDK)" },
        { Curve::CanonCLog2, "canon_clog2", "Canon CLog2", "Canon, Canon Log Gamma Curves white paper, with the /0.9 scaling of Canon's EOS C500 Mark II ACES input transform" },
        { Curve::CanonCLog3, "canon_clog3", "Canon CLog3", "Canon, Canon Log Gamma Curves white paper, with the /0.9 scaling of Canon's EOS C500 Mark II ACES input transform" },
        { Curve::DjiDLog, "dji_dlog", "DJI DLog", "DJI, D-Log and D-Gamut white paper (2017)" },
        { Curve::FujifilmFLog, "fujifilm_flog", "Fujifilm FLog", "Fujifilm, F-Log Data Sheet Ver.1.0" },
        { Curve::FujifilmFLog2, "fujifilm_flog2", "Fujifilm FLog2", "Fujifilm, F-Log2 Data Sheet Ver.1.0" },
        { Curve::GoProProtune, "gopro_protune", "GoPro ProTune", "GoPro Protune Flat, as in the HPD OpenColorIO ACES 1.0.3 config (aces_ocio/colorspaces/gopro.py)" },
        { Curve::LeicaLLog, "leica_llog", "Leica LLog", "Leica, L-Log Reference Manual" },
        { Curve::NikonNLog, "nikon_nlog", "Nikon NLog", "Nikon, N-Log Specification" },
        { Curve::PanasonicVLog, "panasonic_vlog", "Panasonic VLog", "Panasonic, V-Log/V-Gamut Reference Manual" },
        { Curve::RedLog3G10, "red_log3g10", "Red Log3G10", "RED, White Paper on REDWideGamutRGB and Log3G10 (915-0187 Rev-C)" },
        { Curve::SonySLog2, "sony_slog2", "Sony SLog2", "Sony, S-Log2 Technical Paper V1.0" },
        { Curve::SonySLog3, "sony_slog3", "Sony SLog3", "Sony, Technical Summary for S-Gamut3.Cine/S-Log3 and S-Gamut3/S-Log3" },
        { Curve::DaVinciIntermediate, "davinci_intermediate", "DaVinci Intermediate", "Blackmagic Design, DaVinci Resolve 17 Wide Gamut Intermediate" },
        { Curve::FilmlightTLog, "filmlight_tlog", "Filmlight TLog", "FilmLight, FilmLight_TLog_EGamut.flspace (Baselight)" },
        { Curve::KodakCineon, "kodak_cineon", "Kodak Cineon", "Kodak Cineon, as in the Cineon LUT of the imageworks OpenColorIO-Configs" },
    };

    Mat3
    zeros()
    {
        return Mat3 { { { 0., 0., 0. }, { 0., 0., 0. }, { 0., 0., 0. } } };
    }

    Mat3
    diag(const std::array<double, 3>& v)
    {
        Mat3 m = zeros();

        m[0][0] = v[0];
        m[1][1] = v[1];
        m[2][2] = v[2];

        return m;
    }

    bool
    sameWhite(const Xy& a,
              const Xy& b)
    {
        return a.x == b.x && a.y == b.y;
    }

    const Mat3&
    coneResponse(Adaptation adaptation)
    {
        static const Mat3 kCat02 = { { { 0.7328, 0.4296, -0.1624 }, { -0.7036, 1.6975, 0.0061 }, { 0.003, 0.0136, 0.9834 } } };
        static const Mat3 kBradford = { { { 0.8951, 0.2664, -0.1614 }, { -0.7502, 1.7135, 0.0367 }, { 0.0389, -0.0685, 1.0296 } } };

        return adaptation == Adaptation::Bradford ? kBradford : kCat02;
    }

    // GamutConvert's precomputed matrices carry D65 XYZ: gamuts whose white is not D65 (ACES) are
    // CAT02-adapted to D65, D65 gamuts are untouched, and the XYZ entries are the identity.
    Mat3
    toXyzPrecomputed(Gamut gamut)
    {
        const GamutInfo& info = gamutInfo(gamut);

        return info.isRgb ? rgbToXyzAdapted(info.chromaticities, kWhiteD65, Adaptation::CAT02) : identity();
    }

    Mat3
    convertAdapted(Gamut in,
                   Gamut out,
                   Adaptation adaptation)
    {
        const GamutInfo& inInfo = gamutInfo(in);
        const GamutInfo& outInfo = gamutInfo(out);

        if (!inInfo.isRgb && !outInfo.isRgb) {
            return identity();
        }
        if (in == Gamut::XYZ) {
            return inverse(npm(outInfo.chromaticities));
        }
        if (in == Gamut::XYZD65) {
            return inverse(rgbToXyzAdapted(outInfo.chromaticities, kWhiteD65, adaptation));
        }
        if (out == Gamut::XYZ) {
            return npm(inInfo.chromaticities);
        }
        if (out == Gamut::XYZD65) {
            return rgbToXyzAdapted(inInfo.chromaticities, kWhiteD65, adaptation);
        }

        return rgbToRgb(inInfo.chromaticities, outInfo.chromaticities, adaptation);
    }

    float
    encodeAcescc(float x)
    {
        const float A = 9.72f;
        const float B = 17.52f;

        return x <= 0.0f ? (-16.0f + A) / B : x < powf(2.0f, -15.0f) ? (log2f(powf(2.0f, -16.0f) + x / 2.0f) + A) / B
                                                                     : (log2f(x) + A) / B;
    }

    float
    decodeAcescc(float x)
    {
        const float A = 9.72f;
        const float B = 17.52f;

        return x <= (A - 15.0f) / B ? (powf(2.0f, x * B - A) - powf(2.0f, -16.0f)) * 2.0f : x < (log2f(65504.0f) + A) / B ? powf(2.0f, x * B - A)
            : std::isnan(x)                                                                                               ? x
                                                                                                                          : 65504.0f;
    }

    constexpr float kAcescctCut1 = 0.0078125f;
    constexpr float kAcescctCut2 = 0.155251141552511f;
    constexpr float kAcescctA = 10.5402377416545f;
    constexpr float kAcescctB = 0.0729055341958355f;
    constexpr float kAcescctC = 9.72f;
    constexpr float kAcescctD = 17.52f;

    float
    encodeAcescct(float x)
    {
        return x <= kAcescctCut1 ? kAcescctA * x + kAcescctB : (log2f(x) + kAcescctC) / kAcescctD;
    }

    float
    decodeAcescct(float x)
    {
        return x <= kAcescctCut2 ? (x - kAcescctB) / kAcescctA : exp2f(x * kAcescctD - kAcescctC);
    }

    namespace LogC3 {
        constexpr float cut = 0.010591f;
        constexpr float a = 5.555556f;
        constexpr float b = 0.052272f;
        constexpr float c = 0.247190f;
        constexpr float d = 0.385537f;
        constexpr float e = 5.367655f;
        constexpr float f = 0.092809f;
    } // namespace LogC3

    float
    encodeLogC3(float x)
    {
        using namespace LogC3;

        return x < cut ? e * x + f : c * log10f(a * x + b) + d;
    }

    float
    decodeLogC3(float x)
    {
        using namespace LogC3;

        return x < e * cut + f ? (x - f) / e : (exp10f((x - d) / c) - b) / a;
    }

    struct LogC4Constants {
        float a;
        float b;
        float c;
        float s;
        float t;
    };

    LogC4Constants
    logC4Constants()
    {
        LogC4Constants k;

        k.a = (exp2f(18.0f) - 16.0f) / 117.45f;
        k.b = (1023.0f - 95.0f) / 1023.0f;
        k.c = 95.0f / 1023.0f;
        k.s = (7.0f * logf(2.0f) * exp2f(7.0f - 14.0f * k.c / k.b)) / (k.a * k.b);
        k.t = (exp2f(14.0f * (-k.c / k.b) + 6.0f) - 64.0f) / k.a;

        return k;
    }

    float
    encodeLogC4(float x)
    {
        static const LogC4Constants k = logC4Constants();

        return x < k.t ? (x - k.t) / k.s : (log2f(k.a * x + 64.0f) - 6.0f) / 14.0f * k.b + k.c;
    }

    float
    decodeLogC4(float x)
    {
        static const LogC4Constants k = logC4Constants();

        return x < k.t ? x * k.s + k.t : (exp2f(14.0f * (x - k.c) / k.b + 6.0f) - 64.0f) / k.a;
    }

    namespace Gen5 {
        constexpr float A = 0.08692876065491224f;
        constexpr float B = 0.005494072432257808f;
        constexpr float C = 0.5300133392291939f;
        constexpr float D = 8.283605932402494f;
        constexpr float E = 0.09246575342465753f;
        constexpr float LIN_CUT = 0.005f;
    } // namespace Gen5

    float
    encodeGen5(float x)
    {
        using namespace Gen5;

        return x < LIN_CUT ? D * x + E : A * logf(x + B) + C;
    }

    float
    decodeGen5(float x)
    {
        using namespace Gen5;
        const float LOG_CUT = D * LIN_CUT + E;

        return x < LOG_CUT ? (x - E) / D : expf((x - C) / A) - B;
    }

    namespace CLog2 {
        constexpr float c0 = 0.092864125f;
        constexpr float c1 = 0.24136077f;
        constexpr float c2 = 87.099375f;
    } // namespace CLog2

    float
    encodeCLog2(float x)
    {
        using namespace CLog2;

        x /= 0.9f;

        return x < 0.0f ? -c1 * log10f(1.0f - c2 * x) + c0 : c1 * log10f(c2 * x + 1.0f) + c0;
    }

    float
    decodeCLog2(float x)
    {
        using namespace CLog2;

        x = x < c0 ? -(exp10f((c0 - x) / c1) - 1.0f) / c2 : (exp10f((x - c0) / c1) - 1.0f) / c2;

        return x * 0.9f;
    }

    namespace CLog3 {
        constexpr float sp0 = 0.014f;
        constexpr float sp1 = 0.09746547f;
        constexpr float sp2 = 0.15277891f;
        constexpr float c0 = 0.36726845f;
        constexpr float c1 = 14.98325f;
        constexpr float c2 = 0.12783901f;
        constexpr float c3 = 1.9754798f;
        constexpr float c4 = 0.12512219f;
        constexpr float c5 = 0.12240537f;
    } // namespace CLog3

    float
    encodeCLog3(float x)
    {
        using namespace CLog3;

        x /= 0.9f;

        return x < -sp0 ? -c0 * log10f(1.0f - c1 * x) + c2 : x <= sp0 ? c3 * x + c4
                                                                      : c0 * log10f(c1 * x + 1.0f) + c5;
    }

    float
    decodeCLog3(float x)
    {
        using namespace CLog3;

        x = x < sp1 ? -(exp10f((c2 - x) / c0) - 1.0f) / c1 : x <= sp2 ? (x - c4) / c3
                                                                      : (exp10f((x - c5) / c0) - 1.0f) / c1;

        return x * 0.9f;
    }

    float
    encodeDLog(float x)
    {
        return x <= 0.0078f ? 6.025f * x + 0.0929f : (log10f(x * 0.9892f + 0.0108f)) * 0.256663f + 0.584555f;
    }

    float
    decodeDLog(float x)
    {
        return x <= 0.14f ? (x - 0.0929f) / 6.025f : (exp10f((3.89616f * x - 2.27752f)) - 0.0108f) / 0.9892f;
    }

    namespace FLog {
        constexpr float a = 0.555556f;
        constexpr float b = 0.009468f;
        constexpr float c = 0.344676f;
        constexpr float d = 0.790453f;
        constexpr float e = 8.735631f;
        constexpr float f = 0.092864f;
        constexpr float cut1 = 0.00089f;
        constexpr float cut2 = 0.1005377752f;
    } // namespace FLog

    float
    encodeFLog(float x)
    {
        using namespace FLog;

        return x < cut1 ? e * x + f : c * log10f(a * x + b) + d;
    }

    float
    decodeFLog(float x)
    {
        using namespace FLog;

        return x < cut2 ? (x - f) / e : (exp10f(((x - d) / c)) / a - b / a);
    }

    namespace FLog2 {
        constexpr float a = 5.555556f;
        constexpr float b = 0.064829f;
        constexpr float c = 0.245281f;
        constexpr float d = 0.384316f;
        constexpr float e = 8.799461f;
        constexpr float f = 0.092864f;
        constexpr float cut1 = 0.000889f;
        constexpr float cut2 = 0.100686685370811f;
    } // namespace FLog2

    float
    encodeFLog2(float x)
    {
        using namespace FLog2;

        return x < cut1 ? e * x + f : c * log10f(a * x + b) + d;
    }

    float
    decodeFLog2(float x)
    {
        using namespace FLog2;

        return x < cut2 ? (x - f) / e : (exp10f(((x - d) / c)) / a - b / a);
    }

    float
    encodeProtune(float x)
    {
        return logf(x * 112.0f + 1.0f) / logf(113.0f);
    }

    float
    decodeProtune(float x)
    {
        return (powf(113.0f, x) - 1.0f) / 112.0f;
    }

    namespace LLog {
        constexpr float a = 8.0f;
        constexpr float b = 0.09f;
        constexpr float c = 0.27f;
        constexpr float d = 1.3f;
        constexpr float e = 0.0115f;
        constexpr float f = 0.6f;
        constexpr float c0 = 0.006f;
        constexpr float c1 = 0.138f;
    } // namespace LLog

    float
    encodeLLog(float x)
    {
        using namespace LLog;

        return x < c0 ? a * x + b : c * log10f(d * x + e) + f;
    }

    float
    decodeLLog(float x)
    {
        using namespace LLog;

        return x < c1 ? (x - b) / a : (exp10f((x - f) / c) - e) / d;
    }

    namespace NLog {
        constexpr float a = 619.0f / 1023.0f;
        constexpr float b = 150.0f / 1023.0f;
        constexpr float c = 650.0f / 1023.0f;
        constexpr float d = 0.0075f;
        constexpr float c0 = 452.0f / 1023.0f;
        constexpr float c1 = 0.328f;
    } // namespace NLog

    float
    encodeNLog(float x)
    {
        using namespace NLog;

        return x > c1 ? b * logf(x) + a : c * powf(x + d, 1.0f / 3.0f);
    }

    float
    decodeNLog(float x)
    {
        using namespace NLog;

        return x > c0 ? expf((x - a) / b) : powf(x / c, 3.0f) - d;
    }

    namespace VLog {
        constexpr float cut1 = 0.01f;
        constexpr float cut2 = 0.181f;
        constexpr float b = 0.00873f;
        constexpr float c = 0.241514f;
        constexpr float d = 0.598206f;
    } // namespace VLog

    float
    encodeVLog(float x)
    {
        using namespace VLog;

        return x < cut1 ? 5.6f * x + 0.125f : c * log10f(x + b) + d;
    }

    float
    decodeVLog(float x)
    {
        using namespace VLog;

        return x < cut2 ? (x - 0.125f) / 5.6f : exp10f((x - d) / c) - b;
    }

    namespace Log3G10 {
        constexpr float a = 0.224282f;
        constexpr float b = 155.975327f;
        constexpr float c = 0.01f;
        constexpr float g = 15.1927f;
    } // namespace Log3G10

    float
    encodeLog3G10(float x)
    {
        using namespace Log3G10;

        return x < -c ? (x + c) * g : a * log10f((x + c) * b + 1.0f);
    }

    float
    decodeLog3G10(float x)
    {
        using namespace Log3G10;

        return x < 0.0f ? (x / g) - c : (exp10f(x / a) - 1.0f) / b - c;
    }

    namespace SLog2 {
        constexpr float c0 = 0.432699f;
        constexpr float c1 = 155.0f;
        constexpr float c2 = 219.0f;
        constexpr float c3 = 0.037584f;
        constexpr float c4 = 0.616596f;
        constexpr float c5 = 0.03f;
        constexpr float c6 = 3.53881278538813f;
        constexpr float c7 = 0.030001222851889303f;
    } // namespace SLog2

    float
    encodeSLog2(float x)
    {
        using namespace SLog2;

        x /= 0.9f;
        x = x < 0.0f ? x * c6 + c7 : (c0 * log10f(c1 * x / c2 + c3) + c4) + c5;

        return x * (876.0f / 1023.0f) + 64.0f / 1023.0f;
    }

    float
    decodeSLog2(float x)
    {
        using namespace SLog2;

        x = (x - 64.0f / 1023.0f) / (876.0f / 1023.0f);
        x = x < c7 ? (x - c7) / c6 : c2 * (exp10f((x - c4 - c5) / c0) - c3) / c1;

        return x * 0.9f;
    }

    namespace SLog3 {
        constexpr float a = 0.01125f;
        constexpr float b = 420.0f;
        constexpr float c = 261.5f;
        constexpr float d = 171.2102946929f;
        constexpr float e = 95.0f;
        constexpr float f = 0.18f;
        constexpr float o = 0.01f;
    } // namespace SLog3

    float
    encodeSLog3(float x)
    {
        using namespace SLog3;

        return x < a ? (x * (d - e) / a + e) / 1023.0f : (b + log10f((x + o) / (f + o)) * c) / 1023.0f;
    }

    float
    decodeSLog3(float x)
    {
        using namespace SLog3;

        return x < d / 1023.0f ? (x * 1023.0f - e) * a / (d - e) : (exp10f(((x * 1023.0f - b) / c)) * (f + o) - o);
    }

    namespace DaVinciIntermediate {
        constexpr float A = 0.0075f;
        constexpr float B = 7.0f;
        constexpr float C = 0.07329248f;
        constexpr float M = 10.44426855f;
        constexpr float LIN_CUT = 0.00262409f;
        constexpr float LOG_CUT = 0.02740668f;
    } // namespace DaVinciIntermediate

    float
    encodeDaVinciIntermediate(float x)
    {
        using namespace DaVinciIntermediate;

        return x <= LIN_CUT ? x * M : (log2f(x + A) + B) * C;
    }

    float
    decodeDaVinciIntermediate(float x)
    {
        using namespace DaVinciIntermediate;

        return x <= LOG_CUT ? x / M : exp2f(x / C - B) - A;
    }

    namespace TLog {
        constexpr float o = 0.075f;
        constexpr float A = 0.5520126568606655f;
        constexpr float B = 0.09232902596577353f;
        constexpr float C = 0.0057048244042473785f;
        constexpr float G = 16.184376489665897f;
    } // namespace TLog

    float
    encodeTLog(float x)
    {
        using namespace TLog;

        return x < 0.0f ? G * x + o : logf(x + C) * B + A;
    }

    float
    decodeTLog(float x)
    {
        using namespace TLog;

        return x < o ? (x - o) / G : expf((x - A) / B) - C;
    }

    namespace Cineon {
        constexpr float a = 685.0f;
        constexpr float b = 300.0f;
        constexpr float c = 95.0f;
    } // namespace Cineon

    float
    cineonOffset()
    {
        using namespace Cineon;

        return exp10f((c - a) / b);
    }

    float
    encodeCineon(float x)
    {
        using namespace Cineon;
        static const float off = cineonOffset();

        return (a + b * log10f(x * (1.0f - off) + off)) / 1023.0f;
    }

    float
    decodeCineon(float x)
    {
        using namespace Cineon;
        static const float off = cineonOffset();

        return (exp10f(((1023.0f * x - a) / b)) - off) / (1.0f - off);
    }

    const CurveFn kEncoders[kCurveCount] = {
        encodeAcescc,
        encodeAcescct,
        encodeLogC3,
        encodeLogC4,
        encodeGen5,
        encodeCLog2,
        encodeCLog3,
        encodeDLog,
        encodeFLog,
        encodeFLog2,
        encodeProtune,
        encodeLLog,
        encodeNLog,
        encodeVLog,
        encodeLog3G10,
        encodeSLog2,
        encodeSLog3,
        encodeDaVinciIntermediate,
        encodeTLog,
        encodeCineon,
    };

    const CurveFn kDecoders[kCurveCount] = {
        decodeAcescc,
        decodeAcescct,
        decodeLogC3,
        decodeLogC4,
        decodeGen5,
        decodeCLog2,
        decodeCLog3,
        decodeDLog,
        decodeFLog,
        decodeFLog2,
        decodeProtune,
        decodeLLog,
        decodeNLog,
        decodeVLog,
        decodeLog3G10,
        decodeSLog2,
        decodeSLog3,
        decodeDaVinciIntermediate,
        decodeTLog,
        decodeCineon,
    };
} // namespace

Xy
whitePoint(White white)
{
    switch (white) {
    case White::ACES:
        return kWhiteACES;
    case White::D60:
        return kWhiteD60;
    case White::D65:
        return kWhiteD65;
    case White::DCI:
        return kWhiteDCI;
    case White::E:
        return kWhiteE;
    }

    return kWhiteD65;
}

std::array<double, 3>
xyToXyz(const Xy& xy)
{
    return { xy.x / xy.y, 1., (1. - xy.x - xy.y) / xy.y };
}

const GamutInfo&
gamutInfo(Gamut gamut)
{
    return kGamuts[static_cast<int>(gamut)];
}

bool
gamutFromId(const std::string& id,
            Gamut* gamut)
{
    for (const GamutInfo& info : kGamuts) {
        if (id == info.id) {
            *gamut = info.gamut;

            return true;
        }
    }

    return false;
}

const AdaptationInfo&
adaptationInfo(Adaptation adaptation)
{
    return kAdaptations[static_cast<int>(adaptation)];
}

bool
adaptationFromId(const std::string& id,
                 Adaptation* adaptation)
{
    for (const AdaptationInfo& info : kAdaptations) {
        if (id == info.id) {
            *adaptation = info.adaptation;

            return true;
        }
    }

    return false;
}

Mat3
identity()
{
    return diag({ 1., 1., 1. });
}

Mat3
multiply(const Mat3& a,
         const Mat3& b)
{
    Mat3 c = zeros();

    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            c[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
        }
    }

    return c;
}

std::array<double, 3>
matVec(const Mat3& m,
       const std::array<double, 3>& v)
{
    return { m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2],
             m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2],
             m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2] };
}

Mat3
inverse(const Mat3& m)
{
    const double d = m[0][0] * (m[1][1] * m[2][2] - m[2][1] * m[1][2]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);

    if (d == 0.) {
        return identity();
    }

    const double id = 1. / d;
    Mat3 c;

    c[0][0] = id * (m[1][1] * m[2][2] - m[2][1] * m[1][2]);
    c[0][1] = id * (m[0][2] * m[2][1] - m[0][1] * m[2][2]);
    c[0][2] = id * (m[0][1] * m[1][2] - m[0][2] * m[1][1]);
    c[1][0] = id * (m[1][2] * m[2][0] - m[1][0] * m[2][2]);
    c[1][1] = id * (m[0][0] * m[2][2] - m[0][2] * m[2][0]);
    c[1][2] = id * (m[1][0] * m[0][2] - m[0][0] * m[1][2]);
    c[2][0] = id * (m[1][0] * m[2][1] - m[2][0] * m[1][1]);
    c[2][1] = id * (m[2][0] * m[0][1] - m[0][0] * m[2][1]);
    c[2][2] = id * (m[0][0] * m[1][1] - m[1][0] * m[0][1]);

    return c;
}

Mat3
npm(const Chromaticities& p)
{
    const Mat3 P = { { { p.r.x, p.g.x, p.b.x },
                       { p.r.y, p.g.y, p.b.y },
                       { 1. - p.r.x - p.r.y, 1. - p.g.x - p.g.y, 1. - p.b.x - p.b.y } } };

    return multiply(P, diag(matVec(inverse(P), xyToXyz(p.w))));
}

Mat3
cat(const Xy& ws,
    const Xy& wd,
    Adaptation adaptation)
{
    if (adaptation == Adaptation::None || sameWhite(ws, wd)) {
        return identity();
    }

    const Mat3& mcat = coneResponse(adaptation);
    const std::array<double, 3> sm = matVec(mcat, xyToXyz(ws));
    const std::array<double, 3> dm = matVec(mcat, xyToXyz(wd));
    const Mat3 smat = diag({ dm[0] / sm[0], dm[1] / sm[1], dm[2] / sm[2] });

    return multiply(multiply(inverse(mcat), smat), mcat);
}

Mat3
rgbToRgb(const Chromaticities& src,
         const Chromaticities& dst,
         Adaptation adaptation)
{
    return multiply(inverse(npm(dst)), multiply(cat(src.w, dst.w, adaptation), npm(src)));
}

Mat3
rgbToXyzAdapted(const Chromaticities& chromaticities,
                const Xy& wd,
                Adaptation adaptation)
{
    return multiply(cat(chromaticities.w, wd, adaptation), npm(chromaticities));
}

Mat3
gamutConvertMatrix(Gamut in,
                   Gamut out,
                   Adaptation adaptation,
                   bool invert)
{
    if (in == out) {
        return identity();
    }

    Mat3 m = adaptation == Adaptation::None ? multiply(inverse(toXyzPrecomputed(out)), toXyzPrecomputed(in)) : convertAdapted(in, out, adaptation);

    return invert ? inverse(m) : m;
}

Mat3f
toFloat(const Mat3& m)
{
    Mat3f f;

    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            f[i][j] = static_cast<float>(m[i][j]);
        }
    }

    return f;
}

const CurveInfo&
curveInfo(Curve curve)
{
    return kCurves[static_cast<int>(curve)];
}

bool
curveFromId(const std::string& id,
            Curve* curve)
{
    for (const CurveInfo& info : kCurves) {
        if (id == info.id) {
            *curve = info.curve;

            return true;
        }
    }

    return false;
}

float
encode(Curve curve,
       float x)
{
    return kEncoders[static_cast<int>(curve)](x);
}

float
decode(Curve curve,
       float x)
{
    return kDecoders[static_cast<int>(curve)](x);
}

CurveFn
encoder(Curve curve)
{
    return kEncoders[static_cast<int>(curve)];
}

CurveFn
decoder(Curve curve)
{
    return kDecoders[static_cast<int>(curve)];
}

namespace {
    inline float
    spowDisplay(float a,
                float b)
    {
        return a <= 0.0f ? a : std::pow(a, b);
    }

    inline float
    hlgOetf(float x)
    {
        return x <= 1.0f / 12.0f ? std::sqrt(3.0f * x) : 0.17883277f * std::log(12.0f * x - 0.28466892f) + 0.55991073f;
    }
} // namespace

void
encodeDisplay(DisplayEncoding encoding,
              float rgb[3],
              float power)
{
    switch (encoding) {
    case DisplayEncoding::Power: {
        const float e = 1.0f / power;
        for (int c = 0; c < 3; ++c) {
            rgb[c] = spowDisplay(rgb[c], e);
        }
        break;
    }
    case DisplayEncoding::PQ: {
        const float m1 = 2610.0f / 16384.0f;
        const float m2 = 2523.0f / 32.0f;
        const float c1 = 107.0f / 128.0f;
        const float c2 = 2413.0f / 128.0f;
        const float c3 = 2392.0f / 128.0f;
        for (int c = 0; c < 3; ++c) {
            const float v = spowDisplay(rgb[c], m1);
            rgb[c] = spowDisplay((c1 + c2 * v) / (1.0f + c3 * v), m2);
        }
        break;
    }
    case DisplayEncoding::HLG: {
        const float yd = 0.2627f * rgb[0] + 0.6780f * rgb[1] + 0.0593f * rgb[2];
        const float g = spowDisplay(yd, (1.0f - 1.2f) / 1.2f);
        for (int c = 0; c < 3; ++c) {
            rgb[c] = hlgOetf(rgb[c] * g);
        }
        break;
    }
    }
}
} // namespace CameraColour

NATRON_NAMESPACE_EXIT
