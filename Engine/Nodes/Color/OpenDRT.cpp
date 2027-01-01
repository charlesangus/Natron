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

#include "OpenDRT.h"

#include <cmath>

NATRON_NAMESPACE_ENTER

namespace OpenDRT {
namespace {

    using CameraColour::Mat3f;

    struct LookValues {
        float contrast;
        float shoulderClip;
        float toe;
        float offset;
        bool enableContrastHigh;
        float contrastHigh;
        float contrastHighPivot;
        float contrastHighStrength;
        bool enableContrastLow;
        float contrastLow;
        float contrastLowWidth;
        int creativeWhite;
        float creativeWhiteLimit;
        float renderSpaceStrength;
        float renderSpaceWeightR;
        float renderSpaceWeightB;
        bool enablePurityCompressHigh;
        float purityLimitLow;
        float purityLimitLowR;
        float purityLimitLowG;
        float purityLimitLowB;
        float purityLimitHigh;
        float purityLimitHighR;
        float purityLimitHighB;
        bool enablePuritySoftclip;
        float puritySoftclipC;
        float puritySoftclipM;
        float puritySoftclipY;
        bool enableMidPurity;
        float midPurityLow;
        float midPurityLowRange;
        float midPurityLowStrength;
        float midPurityHigh;
        float midPurityHighRange;
        float midPurityHighStrength;
        bool enableBrilliance;
        float brilliance;
        float brillianceR;
        float brillianceG;
        float brillianceB;
        float brillianceRange;
        float brillianceStrength;
        bool enablePostBrilliance;
        float brilliancePost;
        float postBrillianceR;
        float postBrillianceG;
        float postBrillianceB;
        bool enableHueContrast;
        float hueContrastR;
        float hueContrastRRange;
        bool enableHueshiftRgb;
        float hueshiftR;
        float hueshiftRRange;
        float hueshiftG;
        float hueshiftGRange;
        float hueshiftB;
        float hueshiftBRange;
        bool enableHueshiftCmy;
        float hueshiftC;
        float hueshiftCRange;
        float hueshiftM;
        float hueshiftMRange;
        float hueshiftY;
        float hueshiftYRange;
    };

    const LookValues kLooks[kLookPresetCount] = {
        // Standard
        { 1.66f, 0.5f, 0.003f, 0.005f, false, 0.0f, 1.0f, 4.0f, false, 0.0f, 0.5f, 2, 0.25f, 0.35f, 0.25f, 0.55f, true, 0.25f, 0.5f, 0.0f, 0.1f, 0.25f, 0.5f, 0.0f, true, 0.06f, 0.08f, 0.06f, true, 0.4f, 0.25f, 0.5f, -0.8f, 0.35f, 0.4f, true, 0.0f, -2.5f, -1.5f, -1.5f, 0.5f, 0.35f, true, -0.5f, -1.25f, -1.25f, -0.25f, true, 1.0f, 0.3f, true, 0.6f, 0.6f, 0.35f, 1.0f, 0.66f, 1.0f, true, 0.25f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f },
        // Arriba
        { 1.05f, 0.5f, 0.1f, 0.01f, false, 0.0f, 1.0f, 4.0f, true, 1.5f, 0.2f, 2, 0.25f, 0.35f, 0.25f, 0.55f, true, 0.25f, 0.45f, 0.0f, 0.1f, 0.25f, 0.25f, 0.0f, true, 0.06f, 0.08f, 0.06f, true, 1.0f, 0.4f, 0.5f, -0.8f, 0.66f, 0.6f, true, 0.0f, -2.5f, -1.5f, -1.5f, 0.5f, 0.35f, true, 0.0f, -1.7f, -2.0f, -0.5f, true, 1.0f, 0.3f, true, 0.6f, 0.8f, 0.35f, 1.0f, 0.66f, 1.0f, true, 0.15f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f },
        // Sylvan
        { 1.6f, 0.5f, 0.01f, 0.01f, false, 0.0f, 1.0f, 4.0f, true, 0.25f, 0.75f, 2, 0.25f, 0.25f, 0.25f, 0.55f, true, 0.15f, 0.5f, 0.15f, 0.1f, 0.25f, 0.15f, 0.15f, true, 0.05f, 0.08f, 0.05f, true, 0.5f, 0.5f, 0.5f, -0.8f, 0.5f, 0.5f, true, -1.0f, -2.0f, -2.0f, 0.0f, 0.25f, 0.25f, true, -1.0f, -0.5f, -0.25f, -0.25f, true, 1.0f, 0.4f, true, 0.6f, 1.15f, 0.8f, 1.25f, 0.6f, 1.0f, true, 0.25f, 0.25f, 0.25f, 0.5f, 0.35f, 0.5f },
        // Colorful
        { 1.5f, 0.5f, 0.003f, 0.003f, false, 0.0f, 1.0f, 4.0f, true, 0.4f, 0.5f, 2, 0.25f, 0.35f, 0.25f, 0.55f, true, 0.5f, 1.0f, 0.0f, 0.5f, 0.15f, 0.15f, 0.15f, true, 0.05f, 0.06f, 0.05f, true, 0.8f, 0.5f, 0.4f, -0.8f, 0.4f, 0.4f, true, 0.0f, -1.25f, -1.25f, -0.25f, 0.3f, 0.5f, true, -0.5f, -1.25f, -1.25f, -0.5f, true, 1.0f, 0.4f, true, 0.5f, 0.8f, 0.35f, 1.0f, 0.5f, 1.0f, true, 0.25f, 1.0f, 0.0f, 1.0f, 0.25f, 1.0f },
        // Aery
        { 1.15f, 0.5f, 0.04f, 0.006f, false, 0.0f, 0.0f, 0.5f, true, 0.5f, 2.0f, 1, 0.25f, 0.25f, 0.2f, 0.5f, true, 0.0f, 0.5f, 0.15f, 0.1f, 0.0f, 0.1f, 0.0f, true, 0.05f, 0.08f, 0.05f, true, 0.8f, 0.35f, 0.5f, -0.9f, 0.5f, 0.3f, true, -3.0f, 0.0f, 0.0f, 1.0f, 0.8f, 0.15f, true, -1.0f, -1.0f, -1.0f, 0.0f, true, 0.5f, 0.25f, true, 0.6f, 1.0f, 0.35f, 2.0f, 0.5f, 1.5f, true, 0.35f, 1.0f, 0.25f, 1.0f, 0.35f, 0.5f },
        // Dystopic
        { 1.6f, 0.5f, 0.01f, 0.008f, true, 0.25f, 0.0f, 1.0f, true, 1.0f, 0.75f, 3, 0.25f, 0.2f, 0.25f, 0.55f, true, 0.15f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, true, 0.05f, 0.08f, 0.05f, true, 0.25f, 0.25f, 0.8f, -0.8f, 0.6f, 0.25f, true, -2.0f, -2.0f, -2.0f, 0.0f, 0.35f, 0.35f, true, 0.0f, -1.0f, -1.0f, -1.0f, true, 1.0f, 0.25f, true, 0.7f, 1.33f, 1.0f, 2.0f, 0.75f, 2.0f, true, 1.0f, 0.5f, 1.0f, 1.0f, 1.0f, 0.765f },
        // Umbra
        { 1.8f, 0.5f, 0.001f, 0.015f, false, 0.0f, 1.0f, 4.0f, true, 1.0f, 1.0f, 5, 0.25f, 0.35f, 0.25f, 0.55f, true, 0.0f, 0.5f, 0.0f, 0.15f, 0.25f, 0.25f, 0.0f, true, 0.05f, 0.06f, 0.05f, true, 0.4f, 0.35f, 0.66f, -0.6f, 0.45f, 0.45f, true, -2.0f, -4.5f, -3.0f, -4.0f, 0.35f, 0.3f, true, 0.0f, -2.0f, -1.0f, -0.5f, true, 1.0f, 0.35f, true, 0.66f, 1.0f, 0.5f, 2.0f, 0.85f, 2.0f, true, 0.0f, 1.0f, 0.25f, 1.0f, 0.66f, 0.66f },
        // Base
        { 1.66f, 0.5f, 0.003f, 0.005f, false, 0.0f, 1.0f, 4.0f, false, 0.0f, 0.5f, 2, 0.25f, 0.35f, 0.25f, 0.55f, true, 0.5f, 0.5f, 0.15f, 0.15f, 0.8f, 0.5f, 0.0f, true, 0.05f, 0.06f, 0.05f, false, 0.0f, 0.5f, 0.5f, 0.0f, 0.5f, 0.5f, false, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.35f, true, -0.5f, -1.6f, -1.6f, -0.8f, false, 0.0f, 0.25f, false, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, false, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f },
    };

    struct TonescaleValues {
        float contrast;
        float shoulderClip;
        float toe;
        float offset;
        bool enableContrastHigh;
        float contrastHigh;
        float contrastHighPivot;
        float contrastHighStrength;
        bool enableContrastLow;
        float contrastLow;
        float contrastLowWidth;
    };

    const TonescaleValues kTonescales[kTonescalePresetCount] = {
        // Low Contrast
        { 1.4f, 0.5f, 0.003f, 0.005f, false, 0.0f, 1.0f, 4.0f, false, 0.0f, 0.5f },
        // Medium Contrast
        { 1.66f, 0.5f, 0.003f, 0.005f, false, 0.0f, 1.0f, 4.0f, false, 0.0f, 0.5f },
        // High Contrast
        { 1.4f, 0.5f, 0.003f, 0.005f, false, 0.0f, 1.0f, 4.0f, true, 1.0f, 0.5f },
        // Arriba Tonescale
        { 1.05f, 0.5f, 0.1f, 0.01f, false, 0.0f, 1.0f, 4.0f, true, 1.5f, 0.2f },
        // Sylvan Tonescale
        { 1.6f, 0.5f, 0.01f, 0.01f, false, 0.0f, 1.0f, 4.0f, true, 0.25f, 0.75f },
        // Colorful Tonescale
        { 1.5f, 0.5f, 0.003f, 0.003f, false, 0.0f, 1.0f, 4.0f, true, 0.4f, 0.5f },
        // Aery Tonescale
        { 1.15f, 0.5f, 0.04f, 0.006f, false, 0.0f, 0.0f, 0.5f, true, 0.5f, 2.0f },
        // Dystopic Tonescale
        { 1.6f, 0.5f, 0.01f, 0.008f, true, 0.25f, 0.0f, 1.0f, true, 1.0f, 0.75f },
        // Umbra Tonescale
        { 1.8f, 0.5f, 0.001f, 0.015f, false, 0.0f, 1.0f, 4.0f, true, 1.0f, 1.0f },
        // ACES-1.x
        { 1.0f, 0.35f, 0.02f, 0.0f, true, 0.55f, 0.0f, 2.0f, true, 1.13f, 1.0f },
        // ACES-2.0
        { 1.15f, 0.5f, 0.04f, 0.0f, false, 1.0f, 1.0f, 1.0f, false, 1.0f, 0.6f },
        // Marvelous Tonescape
        { 1.5f, 0.5f, 0.003f, 0.01f, true, 0.25f, 0.0f, 4.0f, true, 1.0f, 1.0f },
        // DaGrinchi Tonegroan
        { 1.2f, 0.5f, 0.02f, 0.0f, false, 0.0f, 1.0f, 1.0f, false, 0.0f, 0.6f },
    };

    struct DisplayEncodingValues {
        Surround surround;
        DisplayGamut gamut;
        DisplayEotf eotf;
        bool hdr;
    };

    const DisplayEncodingValues kDisplayEncodings[kDisplayEncodingPresetCount] = {
        { Surround::Dim, DisplayGamut::Rec709, DisplayEotf::Power24, false },
        { Surround::Bright, DisplayGamut::Rec709, DisplayEotf::Power22, false },
        { Surround::Bright, DisplayGamut::P3D65, DisplayEotf::Power22, false },
        { Surround::Dark, DisplayGamut::P3D60, DisplayEotf::Power26, false },
        { Surround::Dark, DisplayGamut::P3DCI, DisplayEotf::Power26, false },
        { Surround::Dark, DisplayGamut::XYZ, DisplayEotf::Power26, false },
        { Surround::Dark, DisplayGamut::Rec2020P3Limited, DisplayEotf::PQ, true },
        { Surround::Dark, DisplayGamut::Rec2020P3Limited, DisplayEotf::HLG, true },
        { Surround::Dark, DisplayGamut::P3D65, DisplayEotf::PQ, true },
    };

    const char* const kLookLabels[kLookPresetCount] = {
        "Standard",
        "Arriba",
        "Sylvan",
        "Colorful",
        "Aery",
        "Dystopic",
        "Umbra",
        "Base",
    };

    const char* const kTonescaleLabels[kTonescalePresetCount] = {
        "Low Contrast",
        "Medium Contrast",
        "High Contrast",
        "Arriba Tonescale",
        "Sylvan Tonescale",
        "Colorful Tonescale",
        "Aery Tonescale",
        "Dystopic Tonescale",
        "Umbra Tonescale",
        "ACES-1.x",
        "ACES-2.0",
        "Marvelous Tonescape",
        "DaGrinchi ToneGroan",
    };

    const char* const kDisplayEncodingLabels[kDisplayEncodingPresetCount] = {
        "Rec.1886 - 2.4 Power / Rec.709",
        "sRGB Display - 2.2 Power / Rec.709",
        "Display P3 - 2.2 Power / P3-D65",
        "DCI - 2.6 Power / P3-D60",
        "DCI - 2.6 Power / P3-DCI",
        "DCI - 2.6 Power / XYZ",
        "Rec.2100 - PQ / Rec.2020 (P3 Limited)",
        "Rec.2100 - HLG / Rec.2020 (P3 Limited)",
        "Dolby - PQ / P3-D65",
    };

    const CameraColour::Gamut kInputGamuts[kInputGamutCount] = {
        CameraColour::Gamut::XYZ,
        CameraColour::Gamut::ACES2065_1,
        CameraColour::Gamut::ACEScg,
        CameraColour::Gamut::P3D65,
        CameraColour::Gamut::Rec2020,
        CameraColour::Gamut::Rec709,
        CameraColour::Gamut::ArriWideGamut3,
        CameraColour::Gamut::ArriWideGamut4,
        CameraColour::Gamut::RedWideGamutRGB,
        CameraColour::Gamut::SonySGamut3,
        CameraColour::Gamut::SonySGamut3Cine,
        CameraColour::Gamut::PanasonicVGamut,
        CameraColour::Gamut::FilmlightEGamut,
        CameraColour::Gamut::FilmlightEGamut2,
        CameraColour::Gamut::DaVinciWideGamut,
    };

    // Indexed from InputTransfer::DaVinciIntermediate; Linear has no curve.
    const CameraColour::Curve kInputCurves[kInputTransferCount - 1] = {
        CameraColour::Curve::DaVinciIntermediate,
        CameraColour::Curve::FilmlightTLog,
        CameraColour::Curve::ACEScct,
        CameraColour::Curve::ArriLogC3,
        CameraColour::Curve::ArriLogC4,
        CameraColour::Curve::RedLog3G10,
        CameraColour::Curve::PanasonicVLog,
        CameraColour::Curve::SonySLog3,
        CameraColour::Curve::FujifilmFLog2,
    };

    // The display side keeps the DCTL's own float matrices: its creative white normalisation
    // factors below were computed from exactly these.
    const Mat3f kP3d65ToXyz = { {
        { 0.486570948648216151f, 0.265667693169093f, 0.198217285234362467f },
        { 0.228974564069748754f, 0.691738521836506193f, 0.079286914093744984f },
        { -4.00000000000000029e-17f, 0.0451133818589026167f, 1.04394436890097575f },
    } };
    const Mat3f kXyzToP3d65 = { {
        { 2.49349691194142542f, -0.93138361791912383f, -0.402710784450716841f },
        { -0.829488969561574696f, 1.76266406031834655f, 0.0236246858419435941f },
        { 0.0358458302437844531f, -0.0761723892680418041f, 0.956884524007687309f },
    } };
    const Mat3f kXyzToRec709 = { {
        { 3.24096994190452348f, -1.53738317757009435f, -0.498610760293003552f },
        { -0.969243636280879506f, 1.87596750150771996f, 0.0415550574071755843f },
        { 0.0556300796969936354f, -0.20397695888897649f, 1.05697151424287816f },
    } };
    const Mat3f kP3ToRec2020 = { {
        { 0.753833034361722221f, 0.198597369052616435f, 0.0475695965856618441f },
        { 0.0457438489653582137f, 0.9417772198116936f, 0.0124789312229481135f },
        { -0.0012103403545183941f, 0.0176017173010899926f, 0.983608623053428777f },
    } };
    const Mat3f kCatD65ToD93 = { {
        { 0.95703423023223877f, -0.0247171502560377121f, 0.0624028593301773071f },
        { -0.0179296955466270447f, 0.990019857883453369f, 0.0248119533061981201f },
        { 0.00127589143812656403f, 0.00427919067442417058f, 1.29345715045928955f },
    } };
    const Mat3f kCatD65ToD75 = { {
        { 0.981001079082489014f, -0.0116619253531098366f, 0.0265614092350006104f },
        { -0.00843488052487373352f, 0.996506094932556152f, 0.0105696544051170349f },
        { 0.000552809564396739006f, 0.00179840810596942902f, 1.12374722957611084f },
    } };
    const Mat3f kCatD65ToD60 = { {
        { 1.01182246208190918f, 0.00778879318386316299f, -0.0157783031463623047f },
        { 0.00561682833358645439f, 1.00150644779205322f, -0.00628517568111419678f },
        { -0.000335735734552145004f, -0.0010509500280022619f, 0.927366673946380615f },
    } };
    const Mat3f kCatD65ToD55 = { {
        { 1.02585089206695557f, 0.0179439820349216461f, -0.0332137793302536011f },
        { 0.0129133854061365128f, 1.00214779376983643f, -0.0132421031594276428f },
        { -0.000719940289855003032f, -0.00218106806278228803f, 0.84868013858795166f },
    } };
    const Mat3f kCatD65ToD50 = { {
        { 1.04257404804229736f, 0.03089117631316185f, -0.052812620997428894f },
        { 0.0221935361623764038f, 1.00185668468475342f, -0.0210737623274326324f },
        { -0.00116488314233720303f, -0.00342052709311246915f, 0.761789083480834961f },
    } };
    const Mat3f kCatD65ToDci = { {
        { 0.991085588932037354f, -0.0273622870445251465f, -0.0183956623077392578f },
        { -0.0191021915525197983f, 1.02583777904510498f, -0.00705372542142868042f },
        { -8.05503223091359977e-05f, -0.00195988826453685804f, 0.878238439559936523f },
    } };
    const Mat3f kCatD60ToD93 = { {
        { 0.946056902408599854f, -0.0319503024220466614f, 0.0831701457500457764f },
        { -0.0231979694217443466f, 0.988745808601379395f, 0.0330617502331733704f },
        { 0.00169203430414199807f, 0.00572328735142946243f, 1.39483106136322021f },
    } };
    const Mat3f kCatD60ToD75 = { {
        { 0.969659984111785889f, -0.019138311967253685f, 0.0450099557638168335f },
        { -0.0138545772060751915f, 0.995133817195892334f, 0.0179062262177467346f },
        { 0.000931452261283994046f, 0.00306008197367191315f, 1.21179807186126709f },
    } };
    const Mat3f kCatD60ToD65 = { {
        { 0.988363921642303467f, -0.00766910053789615631f, 0.0167641639709472656f },
        { -0.0055409618653357029f, 0.998546123504638672f, 0.00667332112789154139f },
        { 0.000351537019014359008f, 0.00112883746623992898f, 1.07833576202392578f },
    } };
    const Mat3f kCatD60ToD55 = { {
        { 1.01380288600921631f, 0.0100131509825587273f, -0.018498346209526062f },
        { 0.00720565160736441612f, 1.00057685375213623f, -0.00737529993057250977f },
        { -0.000401133671402930997f, -0.00121434964239597299f, 0.915135681629180908f },
    } };
    const Mat3f kCatD60ToD50 = { {
        { 1.03025269508361816f, 0.0227910466492176056f, -0.0392656922340393066f },
        { 0.0163766480982303619f, 1.00020599365234375f, -0.0156668238341808319f },
        { -0.000864576781168579947f, -0.00254668481647968292f, 0.821422040462493896f },
    } };
    const Mat3f kCatDciToD93 = { {
        { 0.965685009956359863f, 0.00183745240792632103f, 0.0912967324256896973f },
        { 0.000514572137035429044f, 0.965166747570037842f, 0.036014653742313385f },
        { 0.00154250487685203596f, 0.00702651776373386383f, 1.47287476062774658f },
    } };
    const Mat3f kCatDciToD75 = { {
        { 0.990120768547058105f, 0.0151389474049210548f, 0.0511047691106796265f },
        { 0.0102197211235761642f, 0.971718132495880127f, 0.0200536623597145081f },
        { 0.000743072712793946049f, 0.0042176349088549614f, 1.27959656715393066f },
    } };
    const Mat3f kCatDciToD65 = { {
        { 1.00951600074768066f, 0.0269675441086292267f, 0.0213620811700820923f },
        { 0.0187991037964820862f, 0.975330352783203125f, 0.0082273334264755249f },
        { 0.000134543282911180989f, 0.00217903498560190201f, 1.138663649559021f },
    } };
    const Mat3f kCatDciToD60 = { {
        { 1.02159523963928223f, 0.034848678857088089f, 0.00371252000331878705f },
        { 0.0244968775659799576f, 0.976937234401702881f, 0.00120301544666290305f },
        { -0.00023391586728393999f, 0.000986687839031219049f, 1.05594265460968018f },
    } };
    const Mat3f kCatDciToD55 = { {
        { 1.03594577312469482f, 0.0450937561690807343f, -0.0157573819160461426f },
        { 0.0318740680813789368f, 0.977744519710540771f, -0.00655744969844818115f },
        { -0.000653609400615095984f, -0.000297372229397297014f, 0.966327786445617676f },
    } };
    const Mat3f kCatDciToD50 = { {
        { 1.05306875705718994f, 0.0581297315657138824f, -0.0376100838184356689f },
        { 0.0412359423935413361f, 0.977693676948547363f, -0.0152792222797870636f },
        { -0.00113777676597237609f, -0.00170759297907352404f, 0.867368340492248535f },
    } };

    const float kPi = 3.14159265358979323846f;
    const float kSqrt3 = 1.73205080756887729353f;

    inline float
    sdivf(float a,
          float b)
    {
        return b == 0.0f ? 0.0f : a / b;
    }

    inline float
    spowf(float a,
          float b)
    {
        return a <= 0.0f ? a : std::pow(a, b);
    }

    inline float
    hueOffset(float h,
              float o)
    {
        return std::fmod(h - o + kPi, 2.0f * kPi) - kPi;
    }

    inline float
    gaussWindow(float x,
                float w)
    {
        return std::exp(-x * x / w);
    }

    inline float
    hypot2(float x,
           float y)
    {
        return std::sqrt(std::fmax(0.0f, x * x + y * y));
    }

    inline float
    clampUnit(float x)
    {
        return std::fmin(std::fmax(x, 0.0f), 1.0f);
    }

    ContrastHighCurve
    makeContrastHigh(float p,
                     float pv,
                     float pvLx)
    {
        ContrastHighCurve c;
        c.p = p;
        c.x0 = 0.18f * std::pow(2.0f, pv);
        c.o = c.x0 - c.x0 / p;
        c.s0 = std::pow(c.x0, 1.0f - p) / p;
        c.x1 = c.x0 * std::pow(2.0f, pvLx);
        c.k1 = p * c.s0 * std::pow(c.x1, p) / c.x1;
        c.y1 = c.s0 * std::pow(c.x1, p) + c.o;
        return c;
    }

    inline float
    applyContrastHigh(const ContrastHighCurve& c,
                      float x)
    {
        if (x < c.x0 || c.p == 1.0f) {
            return x;
        }
        return x > c.x1 ? c.k1 * (x - c.x1) + c.y1 : c.s0 * std::pow(x, c.p) + c.o;
    }

    const Mat3f*
    creativeWhiteCat(DisplayGamut gamut,
                     CreativeWhite cwp)
    {
        if (gamut == DisplayGamut::Rec709 || gamut == DisplayGamut::P3D65 || gamut == DisplayGamut::Rec2020P3Limited) {
            switch (cwp) {
            case CreativeWhite::D93:
                return &kCatD65ToD93;
            case CreativeWhite::D75:
                return &kCatD65ToD75;
            case CreativeWhite::D65:
                return nullptr;
            case CreativeWhite::D60:
                return &kCatD65ToD60;
            case CreativeWhite::D55:
                return &kCatD65ToD55;
            case CreativeWhite::D50:
                return &kCatD65ToD50;
            }
        } else if (gamut == DisplayGamut::P3D60) {
            switch (cwp) {
            case CreativeWhite::D93:
                return &kCatD60ToD93;
            case CreativeWhite::D75:
                return &kCatD60ToD75;
            case CreativeWhite::D65:
                return &kCatD60ToD65;
            case CreativeWhite::D60:
                return nullptr;
            case CreativeWhite::D55:
                return &kCatD60ToD55;
            case CreativeWhite::D50:
                return &kCatD60ToD50;
            }
        } else {
            switch (cwp) {
            case CreativeWhite::D93:
                return &kCatDciToD93;
            case CreativeWhite::D75:
                return &kCatDciToD75;
            case CreativeWhite::D65:
                return &kCatDciToD65;
            case CreativeWhite::D60:
                return &kCatDciToD60;
            case CreativeWhite::D55:
                return &kCatDciToD55;
            case CreativeWhite::D50:
                return &kCatDciToD50;
            }
        }
        return nullptr;
    }

    // Peak normalisation after the creative white, so the brightest white stays at display maximum.
    float
    creativeWhiteNorm(DisplayGamut gamut,
                      CreativeWhite cwp)
    {
        const int i = static_cast<int>(cwp);
        switch (gamut) {
        case DisplayGamut::Rec709: {
            const float n[] = { 0.744192699063f, 0.873470832146f, 1.0f, 0.955936992163f, 0.905671332781f, 0.850004385027f };
            return n[i];
        }
        case DisplayGamut::P3D65:
        case DisplayGamut::Rec2020P3Limited: {
            const float n[] = { 0.762687057298f, 0.884054083328f, 1.0f, 0.964320186739f, 0.923076518860f, 0.876572837784f };
            return n[i];
        }
        case DisplayGamut::P3D60: {
            const float n[] = { 0.704956321013f, 0.816715709816f, 0.923382193663f, 1.0f, 0.956138500287f, 0.906801453023f };
            return n[i];
        }
        case DisplayGamut::P3DCI: {
            const float n[] = { 0.665336141225f, 0.770397131382f, 0.870572343302f, 0.891354547503f, 0.855327825187f, 0.814566436117f };
            return n[i];
        }
        case DisplayGamut::XYZ: {
            // 48/52.37 for D65 and warmer, from the DCI specification.
            const float n[] = { 0.707142784007f, 0.815561082617f, 0.916555279740f, 0.916555279740f, 0.916555279740f, 0.916555279740f };
            return n[i];
        }
        }
        return 1.0f;
    }

    CameraColour::DisplayEncoding
    displayEncoding(DisplayEotf eotf)
    {
        switch (eotf) {
        case DisplayEotf::PQ:
            return CameraColour::DisplayEncoding::PQ;
        case DisplayEotf::HLG:
            return CameraColour::DisplayEncoding::HLG;
        default:
            return CameraColour::DisplayEncoding::Power;
        }
    }

    void
    encode(const Baked& b,
           float rgb[3])
    {
        if (b.settings.displayEotf != DisplayEotf::Linear) {
            CameraColour::encodeDisplay(displayEncoding(b.settings.displayEotf), rgb, b.eotfP);
        }
    }
} // namespace

void
applyLook(Settings& s,
          LookPreset look)
{
    const LookValues& v = kLooks[static_cast<int>(look)];
    s.contrast = v.contrast;
    s.shoulderClip = v.shoulderClip;
    s.toe = v.toe;
    s.offset = v.offset;
    s.enableContrastHigh = v.enableContrastHigh;
    s.contrastHigh = v.contrastHigh;
    s.contrastHighPivot = v.contrastHighPivot;
    s.contrastHighStrength = v.contrastHighStrength;
    s.enableContrastLow = v.enableContrastLow;
    s.contrastLow = v.contrastLow;
    s.contrastLowWidth = v.contrastLowWidth;
    s.creativeWhite = static_cast<CreativeWhite>(v.creativeWhite);
    s.creativeWhiteLimit = v.creativeWhiteLimit;
    s.renderSpaceStrength = v.renderSpaceStrength;
    s.renderSpaceWeightR = v.renderSpaceWeightR;
    s.renderSpaceWeightB = v.renderSpaceWeightB;
    s.enablePurityCompressHigh = v.enablePurityCompressHigh;
    s.purityLimitLow = v.purityLimitLow;
    s.purityLimitLowR = v.purityLimitLowR;
    s.purityLimitLowG = v.purityLimitLowG;
    s.purityLimitLowB = v.purityLimitLowB;
    s.purityLimitHigh = v.purityLimitHigh;
    s.purityLimitHighR = v.purityLimitHighR;
    s.purityLimitHighB = v.purityLimitHighB;
    s.enablePuritySoftclip = v.enablePuritySoftclip;
    s.puritySoftclipC = v.puritySoftclipC;
    s.puritySoftclipM = v.puritySoftclipM;
    s.puritySoftclipY = v.puritySoftclipY;
    s.enableMidPurity = v.enableMidPurity;
    s.midPurityLow = v.midPurityLow;
    s.midPurityLowRange = v.midPurityLowRange;
    s.midPurityLowStrength = v.midPurityLowStrength;
    s.midPurityHigh = v.midPurityHigh;
    s.midPurityHighRange = v.midPurityHighRange;
    s.midPurityHighStrength = v.midPurityHighStrength;
    s.enableBrilliance = v.enableBrilliance;
    s.brilliance = v.brilliance;
    s.brillianceR = v.brillianceR;
    s.brillianceG = v.brillianceG;
    s.brillianceB = v.brillianceB;
    s.brillianceRange = v.brillianceRange;
    s.brillianceStrength = v.brillianceStrength;
    s.enablePostBrilliance = v.enablePostBrilliance;
    s.brilliancePost = v.brilliancePost;
    s.postBrillianceR = v.postBrillianceR;
    s.postBrillianceG = v.postBrillianceG;
    s.postBrillianceB = v.postBrillianceB;
    s.enableHueContrast = v.enableHueContrast;
    s.hueContrastR = v.hueContrastR;
    s.hueContrastRRange = v.hueContrastRRange;
    s.enableHueshiftRgb = v.enableHueshiftRgb;
    s.hueshiftR = v.hueshiftR;
    s.hueshiftRRange = v.hueshiftRRange;
    s.hueshiftG = v.hueshiftG;
    s.hueshiftGRange = v.hueshiftGRange;
    s.hueshiftB = v.hueshiftB;
    s.hueshiftBRange = v.hueshiftBRange;
    s.enableHueshiftCmy = v.enableHueshiftCmy;
    s.hueshiftC = v.hueshiftC;
    s.hueshiftCRange = v.hueshiftCRange;
    s.hueshiftM = v.hueshiftM;
    s.hueshiftMRange = v.hueshiftMRange;
    s.hueshiftY = v.hueshiftY;
    s.hueshiftYRange = v.hueshiftYRange;
}

void
applyTonescale(Settings& s,
               TonescalePreset tonescale)
{
    const TonescaleValues& v = kTonescales[static_cast<int>(tonescale)];
    s.contrast = v.contrast;
    s.shoulderClip = v.shoulderClip;
    s.toe = v.toe;
    s.offset = v.offset;
    s.enableContrastHigh = v.enableContrastHigh;
    s.contrastHigh = v.contrastHigh;
    s.contrastHighPivot = v.contrastHighPivot;
    s.contrastHighStrength = v.contrastHighStrength;
    s.enableContrastLow = v.enableContrastLow;
    s.contrastLow = v.contrastLow;
    s.contrastLowWidth = v.contrastLowWidth;
}

void
applyDisplayEncoding(Settings& s,
                     DisplayEncodingPreset encoding)
{
    const DisplayEncodingValues& v = kDisplayEncodings[static_cast<int>(encoding)];
    s.surround = v.surround;
    s.displayGamut = v.gamut;
    s.displayEotf = v.eotf;
    s.displayPeakLuminance = v.hdr ? 1000.0f : 100.0f;
    s.clamp = true;
}

void
applyCreativeWhite(Settings& s,
                   CreativeWhite white,
                   float limit)
{
    s.creativeWhite = white;
    s.creativeWhiteLimit = limit;
}

const char*
lookPresetLabel(LookPreset look)
{
    return kLookLabels[static_cast<int>(look)];
}

const char*
tonescalePresetLabel(TonescalePreset tonescale)
{
    return kTonescaleLabels[static_cast<int>(tonescale)];
}

const char*
displayEncodingPresetLabel(DisplayEncodingPreset encoding)
{
    return kDisplayEncodingLabels[static_cast<int>(encoding)];
}

CameraColour::Mat3
inputToP3(InputGamut gamut)
{
    return CameraColour::gamutConvertMatrix(kInputGamuts[static_cast<int>(gamut)], CameraColour::Gamut::P3D65, CameraColour::Adaptation::None, false);
}

float
linearize(InputTransfer transfer,
          float x)
{
    if (transfer == InputTransfer::Linear) {
        return x;
    }
    if (transfer == InputTransfer::ArriLogC4) {
        // The DCTL tests the code value against the linear-domain break point, so codes below the
        // specification's toe still take the exponential branch.
        return x < -0.7774983977293537f ? x * 0.3033266726886969f - 0.7774983977293537f : (exp2f(14.0f * (x - 0.09286412512218964f) / 0.9071358748778103f + 6.0f) - 64.0f) / 2231.8263090676883f;
    }
    return CameraColour::decode(kInputCurves[static_cast<int>(transfer) - 1], x);
}

float
compressHyperbolicPower(float x,
                        float s,
                        float p)
{
    return spowf(x / (x + s), p);
}

float
compressToeQuadratic(float x,
                     float toe,
                     bool inverse)
{
    if (toe == 0.0f) {
        return x;
    }
    if (!inverse) {
        return spowf(x, 2.0f) / (x + toe);
    }
    return (x + std::sqrt(x * (4.0f * toe + x))) / 2.0f;
}

float
compressToeCubic(float x,
                 float m,
                 float w,
                 bool inverse)
{
    if (m == 1.0f) {
        return x;
    }
    const float x2 = x * x;
    if (!inverse) {
        return x * (x2 + m * w) / (x2 + w);
    }
    const float p0 = x2 - 3.0f * m * w;
    const float p1 = 2.0f * x2 + 27.0f * w - 9.0f * m * w;
    const float p2 = std::pow(std::sqrt(x2 * p1 * p1 - 4.0f * p0 * p0 * p0) / 2.0f + x * p1 / 2.0f, 1.0f / 3.0f);
    return p0 / (3.0f * p2) + p2 / 3.0f + x / 3.0f;
}

float
contrastHigh(float x,
             float p,
             float pv,
             float pvLx,
             bool inverse)
{
    const ContrastHighCurve c = makeContrastHigh(p, pv, pvLx);
    if (x < c.x0 || p == 1.0f) {
        return x;
    }
    if (inverse) {
        return x > c.y1 ? (x - c.y1) / c.k1 + c.x1 : std::pow((x - c.o) / c.s0, 1.0f / p);
    }
    return applyContrastHigh(c, x);
}

float
softplus(float x,
         float s)
{
    if (x > 10.0f * s || s < 1e-4f) {
        return x;
    }
    return s * std::log(std::fmax(0.0f, 1.0f + std::exp(x / s)));
}

void
displayGamutWhitepoint(float rgb[3],
                       float tsn,
                       float cwpLm,
                       DisplayGamut gamut,
                       CreativeWhite cwp)
{
    CameraColour::applyMatrix(kP3d65ToXyz, rgb);

    float neutral[3] = { rgb[0], rgb[1], rgb[2] };
    const float cwpF = std::pow(tsn, 2.0f * cwpLm);

    if (gamut == DisplayGamut::P3DCI || gamut == DisplayGamut::XYZ) {
        // The neutral axis stays D65 so that midtones do not turn green in the DCI container.
        CameraColour::applyMatrix(kCatDciToD65, neutral);
    }
    float white[3] = { rgb[0], rgb[1], rgb[2] };
    if (const Mat3f* cat = creativeWhiteCat(gamut, cwp)) {
        CameraColour::applyMatrix(*cat, white);
    }

    for (int c = 0; c < 3; ++c) {
        rgb[c] = white[c] * cwpF + neutral[c] * (1.0f - cwpF);
    }

    if (gamut == DisplayGamut::Rec709) {
        CameraColour::applyMatrix(kXyzToRec709, rgb);
    } else if (gamut == DisplayGamut::XYZ) {
        CameraColour::applyMatrix(kCatD65ToDci, rgb);
    } else {
        CameraColour::applyMatrix(kXyzToP3d65, rgb);
    }

    const float norm = creativeWhiteNorm(gamut, cwp) * cwpF + 1.0f - cwpF;
    for (int c = 0; c < 3; ++c) {
        rgb[c] *= norm;
    }
}

Baked
bake(const Settings& s,
     const Frame& frame)
{
    Baked b;
    b.settings = s;

    b.inToP3 = CameraColour::toFloat(inputToP3(s.inputGamut));
    b.inLinear = s.inputTransferFunction == InputTransfer::Linear;

    const float tnLp = s.displayPeakLuminance;
    const float tnLg = s.displayGreyLuminance;
    const float tnCon = s.contrast;
    const float tnToe = s.toe;
    const int eotf = static_cast<int>(s.displayEotf);

    const float tsX1 = std::pow(2.0f, 6.0f * s.shoulderClip + 4.0f);
    const float tsY1 = tnLp / 100.0f;
    b.tsX0 = 0.18f + s.offset;
    const float tsY0 = tnLg / 100.0f * (1.0f + s.hdrGreyBoost * std::log2(tsY1));
    const float tsS0 = compressToeQuadratic(tsY0, tnToe, true);
    b.tsP = tnCon / (1.0f + static_cast<float>(static_cast<int>(s.surround)) * 0.05f);
    const float tsS10 = b.tsX0 * (std::pow(tsS0, -1.0f / tnCon) - 1.0f);
    const float tsM1 = tsY1 / std::pow(tsX1 / (tsX1 + tsS10), tnCon);
    b.tsM2 = compressToeQuadratic(tsM1, tnToe, true);
    b.tsS = b.tsX0 * (std::pow(tsS0 / b.tsM2, -1.0f / tnCon) - 1.0f);
    b.tsDsc = static_cast<float>(eotf == 4 ? 0.01 : eotf == 5 ? 0.1
                                                              : 100.0f / tnLp);

    const float ptCmpLf = s.hdrPurity * std::fmin(1.0f, (tnLp - 100.0f) / 900.0f);
    b.sLp100 = b.tsX0 * (std::pow((tnLg / 100.0f), -1.0f / tnCon) - 1.0f);
    b.tsS1 = b.tsS * ptCmpLf + b.sLp100 * (1.0f - ptCmpLf);

    b.rsW[0] = s.renderSpaceWeightR;
    b.rsW[1] = 1.0f - s.renderSpaceWeightR - s.renderSpaceWeightB;
    b.rsW[2] = s.renderSpaceWeightB;

    b.lconM = std::pow(2.0f, -s.contrastLow);
    b.lconW = s.contrastLowWidth / 4.0f;
    b.lconW *= b.lconW;
    b.lconCnstSc = compressToeCubic(b.tsX0, b.lconM, b.lconW, true) / b.tsX0;

    b.hcon = makeContrastHigh(std::pow(2.0f, s.contrastHigh), s.contrastHighPivot, s.contrastHighStrength);

    b.eotfP = 2.0f + eotf * 0.2f;

    b.width = frame.width;
    b.height = frame.height;
    b.renderScale = frame.renderScale;
    return b;
}

void
render(const Baked& b,
       float rgb[3],
       int x,
       int y)
{
    const Settings& s = b.settings;
    const bool crv = s.tonescaleOverlay;

    // The overlay geometry is evaluated in pixels of the format at scale 1, rows counted from the
    // top, so a proxy render draws the same curve.
    float crvTsn = 0.0f;
    float posY = 0.0f;
    const float resY = static_cast<float>(b.height);
    if (crv) {
        const float posX = static_cast<float>(x / b.renderScale);
        posY = static_cast<float>((b.height - 1) - y / b.renderScale);
        crvTsn = CameraColour::decode(CameraColour::Curve::FilmlightTLog, posX / static_cast<float>(b.width));
    }

    if (!b.inLinear) {
        for (int c = 0; c < 3; ++c) {
            rgb[c] = linearize(s.inputTransferFunction, rgb[c]);
        }
    }
    CameraColour::applyMatrix(b.inToP3, rgb);

    const float rsSa = s.renderSpaceStrength;
    float satL = rgb[0] * b.rsW[0] + rgb[1] * b.rsW[1] + rgb[2] * b.rsW[2];
    for (int c = 0; c < 3; ++c) {
        rgb[c] = satL * rsSa + rgb[c] * (1.0f - rsSa);
    }

    for (int c = 0; c < 3; ++c) {
        rgb[c] += s.offset;
    }
    if (crv) {
        crvTsn += s.offset;
    }

    float tsn = std::sqrt(std::fmax(0.0f, rgb[0] * rgb[0] + rgb[1] * rgb[1] + rgb[2] * rgb[2])) / kSqrt3;

    for (int c = 0; c < 3; ++c) {
        rgb[c] = sdivf(rgb[c], tsn);
    }

    const float oppX = rgb[0] - rgb[2];
    const float oppY = rgb[1] - (rgb[0] + rgb[2]) / 2.0f;
    float achD = hypot2(oppX, oppY) / 2.0f;
    achD = (1.25f) * compressToeQuadratic(achD, 0.25f, false);

    const float hue = std::fmod(std::atan2(oppX, oppY) + kPi + 1.10714931f, 2.0f * kPi);

    const float haRgb[3] = {
        gaussWindow(hueOffset(hue, 0.1f), 0.66f),
        gaussWindow(hueOffset(hue, 4.3f), 0.66f),
        gaussWindow(hueOffset(hue, 2.3f), 0.66f),
    };
    const float haRgbHs[3] = {
        gaussWindow(hueOffset(hue, -0.4f), 0.66f),
        haRgb[1],
        gaussWindow(hueOffset(hue, 2.5f), 0.66f),
    };
    const float haCmy[3] = {
        gaussWindow(hueOffset(hue, 3.3f), 0.5f),
        gaussWindow(hueOffset(hue, 1.3f), 0.5f),
        gaussWindow(hueOffset(hue, -1.15f), 0.5f),
    };

    if (s.enableBrilliance) {
        const float brlTsf = std::pow(tsn / (tsn + 1.0f), 1.0f - s.brillianceRange);
        const float brlExf = (s.brilliance + s.brillianceR * haRgb[0] + s.brillianceG * haRgb[1] + s.brillianceB * haRgb[2]) * std::pow(achD, 1.0f / s.brillianceStrength);
        const float brlEx = std::pow(2.0f, brlExf * (brlExf < 0.0f ? brlTsf : 1.0f - brlTsf));
        tsn *= brlEx;
    }

    if (s.enableContrastLow) {
        tsn *= b.lconCnstSc;
        tsn = compressToeCubic(tsn, b.lconM, b.lconW, false);
        if (crv) {
            crvTsn = compressToeCubic(crvTsn * b.lconCnstSc, b.lconM, b.lconW, false);
        }
    }

    if (s.enableContrastHigh) {
        tsn = applyContrastHigh(b.hcon, tsn);
        if (crv) {
            crvTsn = applyContrastHigh(b.hcon, crvTsn);
        }
    }

    const float tsnPt = compressHyperbolicPower(tsn, b.tsS1, b.tsP);
    const float tsnConst = compressHyperbolicPower(tsn, b.sLp100, b.tsP);
    tsn = compressHyperbolicPower(tsn, b.tsS, b.tsP);

    float crvTsnConst = 0.0f;
    if (crv) {
        crvTsnConst = compressHyperbolicPower(crvTsn, b.sLp100, b.tsP);
        crvTsn = compressHyperbolicPower(crvTsn, b.tsS, b.tsP);
    }

    if (s.enableHueContrast) {
        float hcTs = 1.0f - tsnConst;
        // Limits high purity at the bottom end and low purity at the top end.
        float hcC = hcTs * (1.0f - achD) + achD * (1.0f - hcTs);
        hcC *= achD * haRgb[0];
        hcTs = std::pow(hcTs, 1.0f / s.hueContrastRRange);
        const float hcF = s.hueContrastR * (hcC - 2.0f * hcC * hcTs) + 1.0f;
        rgb[1] *= hcF;
        rgb[2] *= hcF;
    }

    if (s.enableHueshiftRgb) {
        const float hs[3] = {
            haRgbHs[0] * achD * std::pow(tsnPt, 1.0f / s.hueshiftRRange),
            haRgbHs[1] * achD * std::pow(tsnPt, 1.0f / s.hueshiftGRange),
            haRgbHs[2] * achD * std::pow(tsnPt, 1.0f / s.hueshiftBRange),
        };
        const float f[3] = { hs[0] * s.hueshiftR, hs[1] * -s.hueshiftG, hs[2] * -s.hueshiftB };
        rgb[0] += f[2] - f[1];
        rgb[1] += f[0] - f[2];
        rgb[2] += f[1] - f[0];
    }

    if (s.enableHueshiftCmy) {
        const float tsnPtCompl = 1.0f - tsnPt;
        const float hs[3] = {
            haCmy[0] * achD * std::pow(tsnPtCompl, 1.0f / s.hueshiftCRange),
            haCmy[1] * achD * std::pow(tsnPtCompl, 1.0f / s.hueshiftMRange),
            haCmy[2] * achD * std::pow(tsnPtCompl, 1.0f / s.hueshiftYRange),
        };
        const float f[3] = { hs[0] * -s.hueshiftC, hs[1] * s.hueshiftM, hs[2] * s.hueshiftY };
        rgb[0] += f[2] - f[1];
        rgb[1] += f[0] - f[2];
        rgb[2] += f[1] - f[0];
    }

    float ptf = 1.0f;
    if (s.enablePurityCompressHigh) {
        const float ptLmlP = 1.0f + 4.0f * (1.0f - tsnPt) * (s.purityLimitLow + s.purityLimitLowR * haRgbHs[0] + s.purityLimitLowG * haRgbHs[1] + s.purityLimitLowB * haRgbHs[2]);
        ptf = 1.0f - std::pow(tsnPt, ptLmlP);

        const float ptLmhP = (1.0f - achD * (s.purityLimitHighR * haRgbHs[0] + s.purityLimitHighB * haRgbHs[2])) * (1.0f - s.purityLimitHigh * achD);
        ptf = std::pow(ptf, ptLmhP);
    }

    if (s.enableMidPurity) {
        float ptmLowF;
        if (s.midPurityLowStrength == 0.0f || s.midPurityLowRange == 0.0f) {
            ptmLowF = 1.0f;
        } else {
            ptmLowF = 1.0f + s.midPurityLow * std::exp(-2.0f * achD * achD / s.midPurityLowStrength) * std::pow(1.0f - tsnConst, 1.0f / s.midPurityLowRange);
        }
        float ptmHighF;
        if (s.midPurityHighStrength == 0.0f || s.midPurityHighRange == 0.0f) {
            ptmHighF = 1.0f;
        } else {
            ptmHighF = 1.0f + s.midPurityHigh * std::exp(-2.0f * achD * achD / s.midPurityHighStrength) * std::pow(tsnPt, 1.0f / (4.0f * s.midPurityHighRange));
        }
        ptf *= ptmLowF * ptmHighF;
    }

    for (int c = 0; c < 3; ++c) {
        rgb[c] = rgb[c] * ptf + 1.0f - ptf;
    }

    satL = rgb[0] * b.rsW[0] + rgb[1] * b.rsW[1] + rgb[2] * b.rsW[2];
    for (int c = 0; c < 3; ++c) {
        rgb[c] = (satL * rsSa - rgb[c]) / (rsSa - 1.0f);
    }

    displayGamutWhitepoint(rgb, tsnConst, s.creativeWhiteLimit, s.displayGamut, s.creativeWhite);

    if (s.enablePostBrilliance) {
        float brlpAchD = hypot2(rgb[0] - rgb[2], rgb[1] - (rgb[0] + rgb[2]) / 2.0f) / 4.0f;
        brlpAchD = 1.1f * (brlpAchD * brlpAchD / (brlpAchD + 0.1f));
        const float brlpHa[3] = { achD * haRgb[0], achD * haRgb[1], achD * haRgb[2] };
        const float brlpM = s.brilliancePost + s.postBrillianceR * brlpHa[0] + s.postBrillianceG * brlpHa[1] + s.postBrillianceB * brlpHa[2];
        const float brlpEx = std::pow(2.0f, brlpM * brlpAchD * tsn);
        for (int c = 0; c < 3; ++c) {
            rgb[c] *= brlpEx;
        }
    }

    if (s.enablePuritySoftclip) {
        rgb[0] = softplus(rgb[0], s.puritySoftclipC);
        rgb[1] = softplus(rgb[1], s.puritySoftclipM);
        rgb[2] = softplus(rgb[2], s.puritySoftclipY);
    }

    tsn *= b.tsM2;
    tsn = compressToeQuadratic(tsn, s.toe, false);
    tsn *= b.tsDsc;

    float crvRgb[3] = { crvTsn, crvTsn, crvTsn };
    if (crv) {
        crvTsn *= b.tsM2;
        crvTsn = compressToeQuadratic(crvTsn, s.toe, false);
        crvTsn *= b.tsDsc;
        // PQ's display scale puts 1.0 at 10000 nits; the overlay plots 1.0 at 1000.
        if (s.displayEotf == DisplayEotf::PQ) {
            crvTsn *= 10.0f;
        }
        crvRgb[0] = crvRgb[1] = crvRgb[2] = crvTsn;
        displayGamutWhitepoint(crvRgb, crvTsnConst, s.creativeWhiteLimit, s.displayGamut, s.creativeWhite);
    }

    for (int c = 0; c < 3; ++c) {
        rgb[c] *= tsn;
    }

    if (s.displayGamut == DisplayGamut::Rec2020P3Limited) {
        for (int c = 0; c < 3; ++c) {
            rgb[c] = std::fmax(rgb[c], 0.0f);
        }
        CameraColour::applyMatrix(kP3ToRec2020, rgb);
    }

    if (s.clamp) {
        for (int c = 0; c < 3; ++c) {
            rgb[c] = clampUnit(rgb[c]);
        }
    }

    encode(b, rgb);

    if (crv) {
        encode(b, crvRgb);
        const float crvW0 = 0.35f;
        for (int c = 0; c < 3; ++c) {
            float dst = resY - posY - crvRgb[c] * resY;
            dst = clampUnit(std::exp(-dst * dst * crvW0));
            rgb[c] = rgb[c] * (1.0f - dst) + 1.0f * dst;
        }
    }
}

GpuBaked
packForGpu(const Baked& b)
{
    const Settings& s = b.settings;
    const auto copy = [](float out[9], const Mat3f& m) {
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                out[r * 3 + c] = m[r][c];
            }
        }
    };
    const Mat3f identity = { { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } } };

    GpuBaked g;
    g.inLinear = b.inLinear ? 1u : 0u;
    g.inLogC4 = s.inputTransferFunction == InputTransfer::ArriLogC4 ? 1u : 0u;
    g.inCurve = b.inLinear ? 0u : static_cast<std::uint32_t>(kInputCurves[static_cast<int>(s.inputTransferFunction) - 1]);
    copy(g.inToP3, b.inToP3);

    g.renderSpaceStrength = s.renderSpaceStrength;
    g.renderSpaceComplement = 1.0f - s.renderSpaceStrength;
    g.renderSpaceStrengthMinusOne = s.renderSpaceStrength - 1.0f;
    for (int c = 0; c < 3; ++c) {
        g.rsW[c] = b.rsW[c];
    }
    g.offset = s.offset;

    g.brilliance = s.enableBrilliance ? 1u : 0u;
    g.brl = s.brilliance;
    g.brlR = s.brillianceR;
    g.brlG = s.brillianceG;
    g.brlB = s.brillianceB;
    g.brlRangeExponent = 1.0f - s.brillianceRange;
    g.brlStrengthExponent = 1.0f / s.brillianceStrength;

    g.contrastLow = s.enableContrastLow ? 1u : 0u;
    g.lconM = b.lconM;
    g.lconW = b.lconW;
    g.lconMW = b.lconM * b.lconW;
    g.lconCnstSc = b.lconCnstSc;

    g.contrastHigh = s.enableContrastHigh ? 1u : 0u;
    g.hconP = b.hcon.p;
    g.hconX0 = b.hcon.x0;
    g.hconO = b.hcon.o;
    g.hconS0 = b.hcon.s0;
    g.hconX1 = b.hcon.x1;
    g.hconK1 = b.hcon.k1;
    g.hconY1 = b.hcon.y1;

    g.tsS = b.tsS;
    g.tsS1 = b.tsS1;
    g.sLp100 = b.sLp100;
    g.tsP = b.tsP;
    g.tsM2 = b.tsM2;
    g.toe = s.toe;
    g.tsDsc = b.tsDsc;

    g.hueContrast = s.enableHueContrast ? 1u : 0u;
    g.hcR = s.hueContrastR;
    g.hcRangeExponent = 1.0f / s.hueContrastRRange;

    g.hueshiftRgb = s.enableHueshiftRgb ? 1u : 0u;
    g.hsR = s.hueshiftR;
    g.hsG = s.hueshiftG;
    g.hsB = s.hueshiftB;
    g.hsRExponent = 1.0f / s.hueshiftRRange;
    g.hsGExponent = 1.0f / s.hueshiftGRange;
    g.hsBExponent = 1.0f / s.hueshiftBRange;

    g.hueshiftCmy = s.enableHueshiftCmy ? 1u : 0u;
    g.hsC = s.hueshiftC;
    g.hsM = s.hueshiftM;
    g.hsY = s.hueshiftY;
    g.hsCExponent = 1.0f / s.hueshiftCRange;
    g.hsMExponent = 1.0f / s.hueshiftMRange;
    g.hsYExponent = 1.0f / s.hueshiftYRange;

    g.purityCompressHigh = s.enablePurityCompressHigh ? 1u : 0u;
    g.ptLml = s.purityLimitLow;
    g.ptLmlR = s.purityLimitLowR;
    g.ptLmlG = s.purityLimitLowG;
    g.ptLmlB = s.purityLimitLowB;
    g.ptLmh = s.purityLimitHigh;
    g.ptLmhR = s.purityLimitHighR;
    g.ptLmhB = s.purityLimitHighB;

    g.midPurity = s.enableMidPurity ? 1u : 0u;
    g.midPurityLow = s.midPurityLowStrength == 0.0f || s.midPurityLowRange == 0.0f ? 0u : 1u;
    g.ptmLow = s.midPurityLow;
    g.ptmLowStrength = s.midPurityLowStrength;
    g.ptmLowExponent = 1.0f / s.midPurityLowRange;
    g.midPurityHigh = s.midPurityHighStrength == 0.0f || s.midPurityHighRange == 0.0f ? 0u : 1u;
    g.ptmHigh = s.midPurityHigh;
    g.ptmHighStrength = s.midPurityHighStrength;
    g.ptmHighExponent = 1.0f / (4.0f * s.midPurityHighRange);

    copy(g.p3ToXyz, kP3d65ToXyz);
    const bool dciNeutral = s.displayGamut == DisplayGamut::P3DCI || s.displayGamut == DisplayGamut::XYZ;
    g.neutralCat = dciNeutral ? 1u : 0u;
    copy(g.neutralToD65, dciNeutral ? kCatDciToD65 : identity);
    const Mat3f* cat = creativeWhiteCat(s.displayGamut, s.creativeWhite);
    g.whiteCat = cat ? 1u : 0u;
    copy(g.whiteCatMatrix, cat ? *cat : identity);
    copy(g.xyzToDisplay, s.displayGamut == DisplayGamut::Rec709 ? kXyzToRec709 : s.displayGamut == DisplayGamut::XYZ ? kCatD65ToDci
                                                                                                                     : kXyzToP3d65);
    g.cwpExponent = 2.0f * s.creativeWhiteLimit;
    g.cwpNorm = creativeWhiteNorm(s.displayGamut, s.creativeWhite);

    g.postBrilliance = s.enablePostBrilliance ? 1u : 0u;
    g.brlp = s.brilliancePost;
    g.brlpR = s.postBrillianceR;
    g.brlpG = s.postBrillianceG;
    g.brlpB = s.postBrillianceB;

    g.puritySoftclip = s.enablePuritySoftclip ? 1u : 0u;
    g.ptlC = s.puritySoftclipC;
    g.ptlM = s.puritySoftclipM;
    g.ptlY = s.puritySoftclipY;
    g.ptlCLimit = 10.0f * s.puritySoftclipC;
    g.ptlMLimit = 10.0f * s.puritySoftclipM;
    g.ptlYLimit = 10.0f * s.puritySoftclipY;

    g.p3Limited = s.displayGamut == DisplayGamut::Rec2020P3Limited ? 1u : 0u;
    copy(g.p3ToRec2020, kP3ToRec2020);
    g.clamp = s.clamp ? 1u : 0u;

    g.encode = s.displayEotf == DisplayEotf::Linear ? 0u : 1u;
    g.encoding = static_cast<std::uint32_t>(displayEncoding(s.displayEotf));
    g.inversePower = 1.0f / b.eotfP;

    g.overlay = s.tonescaleOverlay ? 1u : 0u;
    g.overlayPq = s.displayEotf == DisplayEotf::PQ ? 1u : 0u;
    g.overlayInverseScale = static_cast<float>(1.0 / b.renderScale);
    g.overlayWidth = static_cast<float>(b.width);
    g.overlayHeight = static_cast<float>(b.height);
    g.overlayTopRow = static_cast<float>(b.height - 1);
    return g;
}
} // namespace OpenDRT

NATRON_NAMESPACE_EXIT
