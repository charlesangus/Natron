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
 * pinned at d6e81ea69be2bea68ad93fc08bf4b711d1460395: the OpenDRT v1.1.0 picture formation of
 * display-transforms/opendrt/OpenDRT.dctl, with its look, tonescale and display encoding presets.
 * open-display-transform is distributed under the GNU GPL, version 3, and so is this port: GPL-3.0.
 */

#ifndef Engine_Nodes_Color_OpenDRT_h
#define Engine_Nodes_Color_OpenDRT_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <type_traits>

#include "Engine/Nodes/Color/CameraColour.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The OpenDRT display rendering transform, Qt-free so that both the node and an offline
 * bake can drive it. Settings hold one value per control; bake() derives every per-frame constant
 * once; render() maps one pixel. The float arithmetic follows the DCTL operation for operation.
 **/
namespace OpenDRT {

// Each enum lists its menu in the DCTL's order, so the enumerator value is the DCTL index.
enum class InputGamut {
    XYZ,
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
    FilmlightEGamut,
    FilmlightEGamut2,
    DaVinciWideGamut,
};
constexpr int kInputGamutCount = static_cast<int>(InputGamut::DaVinciWideGamut) + 1;

enum class InputTransfer {
    Linear,
    DaVinciIntermediate,
    FilmlightTLog,
    ACEScct,
    ArriLogC3,
    ArriLogC4,
    RedLog3G10,
    PanasonicVLog,
    SonySLog3,
    FujifilmFLog2,
};
constexpr int kInputTransferCount = static_cast<int>(InputTransfer::FujifilmFLog2) + 1;

enum class CreativeWhite {
    D93,
    D75,
    D65,
    D60,
    D55,
    D50,
};
constexpr int kCreativeWhiteCount = static_cast<int>(CreativeWhite::D50) + 1;

enum class Surround {
    Dark,
    Dim,
    Bright,
};
constexpr int kSurroundCount = static_cast<int>(Surround::Bright) + 1;

enum class DisplayGamut {
    Rec709,
    P3D65,
    Rec2020P3Limited,
    P3D60,
    P3DCI,
    XYZ,
};
constexpr int kDisplayGamutCount = static_cast<int>(DisplayGamut::XYZ) + 1;

enum class DisplayEotf {
    Linear,
    Power22,
    Power24,
    Power26,
    PQ,
    HLG,
};
constexpr int kDisplayEotfCount = static_cast<int>(DisplayEotf::HLG) + 1;

enum class LookPreset {
    Standard,
    Arriba,
    Sylvan,
    Colorful,
    Aery,
    Dystopic,
    Umbra,
    Base,
};
constexpr int kLookPresetCount = static_cast<int>(LookPreset::Base) + 1;

// The DCTL's tonescale menu without its leading "USE LOOK PRESET" entry: the look writes the
// tonescale controls itself, so picking a look is what that entry did.
enum class TonescalePreset {
    LowContrast,
    MediumContrast,
    HighContrast,
    ArribaTonescale,
    SylvanTonescale,
    ColorfulTonescale,
    AeryTonescale,
    DystopicTonescale,
    UmbraTonescale,
    Aces1,
    Aces2,
    MarvelousTonescape,
    DaGrinchiToneGroan,
};
constexpr int kTonescalePresetCount = static_cast<int>(TonescalePreset::DaGrinchiToneGroan) + 1;

enum class DisplayEncodingPreset {
    Rec1886,
    SrgbDisplay,
    DisplayP3,
    DciP3D60,
    DciP3Dci,
    DciXyz,
    Rec2100Pq,
    Rec2100Hlg,
    DolbyPq,
};
constexpr int kDisplayEncodingPresetCount = static_cast<int>(DisplayEncodingPreset::DolbyPq) + 1;

// One field per control, named after the control's script name. The defaults are the DCTL's: the
// Standard look with the Rec.1886 display encoding. The input is the exception: it defaults to
// scene-linear E-Gamut, the working space of a linear compositing pipeline.
struct Settings {
    InputGamut inputGamut = InputGamut::FilmlightEGamut;
    InputTransfer inputTransferFunction = InputTransfer::Linear;

    float displayPeakLuminance = 100.0f;
    float hdrGreyBoost = 0.13f;
    float hdrPurity = 0.5f;
    float displayGreyLuminance = 10.0f;
    bool tonescaleOverlay = false;

    float contrast = 1.66f;
    float shoulderClip = 0.5f;
    float toe = 0.003f;
    float offset = 0.005f;
    bool enableContrastHigh = false;
    float contrastHigh = 0.0f;
    float contrastHighPivot = 1.0f;
    float contrastHighStrength = 4.0f;
    bool enableContrastLow = false;
    float contrastLow = 0.0f;
    float contrastLowWidth = 0.5f;
    CreativeWhite creativeWhite = CreativeWhite::D65;
    float creativeWhiteLimit = 0.25f;
    float renderSpaceStrength = 0.35f;
    float renderSpaceWeightR = 0.25f;
    float renderSpaceWeightB = 0.55f;
    bool enablePurityCompressHigh = true;
    float purityLimitLow = 0.25f;
    float purityLimitLowR = 0.5f;
    float purityLimitLowG = 0.0f;
    float purityLimitLowB = 0.1f;
    float purityLimitHigh = 0.25f;
    float purityLimitHighR = 0.5f;
    float purityLimitHighB = 0.0f;
    bool enablePuritySoftclip = true;
    float puritySoftclipC = 0.06f;
    float puritySoftclipM = 0.08f;
    float puritySoftclipY = 0.06f;
    bool enableMidPurity = true;
    float midPurityLow = 0.4f;
    float midPurityLowRange = 0.25f;
    float midPurityLowStrength = 0.5f;
    float midPurityHigh = -0.8f;
    float midPurityHighRange = 0.35f;
    float midPurityHighStrength = 0.4f;
    bool enableBrilliance = true;
    float brilliance = 0.0f;
    float brillianceR = -2.5f;
    float brillianceG = -1.5f;
    float brillianceB = -1.5f;
    float brillianceRange = 0.5f;
    float brillianceStrength = 0.35f;
    bool enablePostBrilliance = true;
    float brilliancePost = -0.5f;
    float postBrillianceR = -1.25f;
    float postBrillianceG = -1.25f;
    float postBrillianceB = -0.25f;
    bool enableHueContrast = true;
    float hueContrastR = 1.0f;
    float hueContrastRRange = 0.3f;
    bool enableHueshiftRgb = true;
    float hueshiftR = 0.6f;
    float hueshiftRRange = 0.6f;
    float hueshiftG = 0.35f;
    float hueshiftGRange = 1.0f;
    float hueshiftB = 0.66f;
    float hueshiftBRange = 1.0f;
    bool enableHueshiftCmy = true;
    float hueshiftC = 0.25f;
    float hueshiftCRange = 1.0f;
    float hueshiftM = 0.0f;
    float hueshiftMRange = 1.0f;
    float hueshiftY = 0.0f;
    float hueshiftYRange = 1.0f;

    bool clamp = true;
    Surround surround = Surround::Dim;
    DisplayGamut displayGamut = DisplayGamut::Rec709;
    DisplayEotf displayEotf = DisplayEotf::Power24;
};

// Each writes the fields its DCTL preset branch sets, and no others.
void applyLook(Settings& settings, LookPreset look);
void applyTonescale(Settings& settings, TonescalePreset tonescale);
// Also writes displayPeakLuminance, 1000 nits for the HDR encodings and 100 for the others, and
// turns clamp on, as the DCTL's preset mode does.
void applyDisplayEncoding(Settings& settings, DisplayEncodingPreset encoding);
// The DCTL's Creative White preset for any entry but "USE LOOK PRESET": the white and its limit.
void applyCreativeWhite(Settings& settings, CreativeWhite white, float limit);

const char* lookPresetLabel(LookPreset look);
const char* tonescalePresetLabel(TonescalePreset tonescale);
const char* displayEncodingPresetLabel(DisplayEncodingPreset encoding);

// The input gamut to P3-D65 as the camera-colour library derives it.
CameraColour::Mat3 inputToP3(InputGamut gamut);
// Input code value to scene linear.
float linearize(InputTransfer transfer, float x);

// The DCTL's helper functions, operation for operation.
float compressHyperbolicPower(float x, float s, float p);
float compressToeQuadratic(float x, float toe, bool inverse);
float compressToeCubic(float x, float m, float w, bool inverse);
float contrastHigh(float x, float p, float pv, float pvLx, bool inverse);
float softplus(float x, float s);
void displayGamutWhitepoint(float rgb[3], float tsn, float cwpLm, DisplayGamut gamut, CreativeWhite cwp);

// The output format in pixels at render scale 1, and the scale of the pixels render() is given.
struct Frame {
    int width = 1920;
    int height = 1080;
    double renderScale = 1.0;
};

// Contrast High's curve constants, which depend on the controls only.
struct ContrastHighCurve {
    float p;
    float x0;
    float o;
    float s0;
    float x1;
    float k1;
    float y1;
};

struct Baked {
    Settings settings;

    CameraColour::Mat3f inToP3;
    bool inLinear;

    float rsW[3];
    float tsX0;
    float tsS;
    float tsS1;
    float tsP;
    float tsM2;
    float tsDsc;
    float sLp100;
    float lconM;
    float lconW;
    float lconCnstSc;
    ContrastHighCurve hcon;
    float eotfP;

    int width;
    int height;
    double renderScale;
};

Baked bake(const Settings& settings, const Frame& frame = Frame());

// Maps one RGB pixel in place. (x, y) is the pixel at the baked render scale, y counted upwards
// from the bottom row; only the tonescale overlay reads it.
void render(const Baked& baked, float rgb[3], int x, int y);

/**
 * @brief Baked as opendrt.slang reads it: 32-bit words only, in the order of odLoadBaked(), so the
 * C++ layout is the word layout. Switches are 0 or 1. Every constant render() derives from the
 * controls is derived here, reciprocals included, so the GPU never recomputes one: its division
 * and transcendentals are not correctly rounded. Matrices are row-major and applied only when
 * their switch is set, as render() skips them.
 **/
struct GpuBaked {
    std::uint32_t inLinear;
    std::uint32_t inLogC4;
    std::uint32_t inCurve;
    float inToP3[9];

    float renderSpaceStrength;
    float renderSpaceComplement;
    float renderSpaceStrengthMinusOne;
    float rsW[3];
    float offset;

    std::uint32_t brilliance;
    float brl;
    float brlR;
    float brlG;
    float brlB;
    float brlRangeExponent;
    float brlStrengthExponent;

    std::uint32_t contrastLow;
    float lconM;
    float lconW;
    float lconMW;
    float lconCnstSc;

    std::uint32_t contrastHigh;
    float hconP;
    float hconX0;
    float hconO;
    float hconS0;
    float hconX1;
    float hconK1;
    float hconY1;

    float tsS;
    float tsS1;
    float sLp100;
    float tsP;
    float tsM2;
    float toe;
    float tsDsc;

    std::uint32_t hueContrast;
    float hcR;
    float hcRangeExponent;

    std::uint32_t hueshiftRgb;
    float hsR;
    float hsG;
    float hsB;
    float hsRExponent;
    float hsGExponent;
    float hsBExponent;

    std::uint32_t hueshiftCmy;
    float hsC;
    float hsM;
    float hsY;
    float hsCExponent;
    float hsMExponent;
    float hsYExponent;

    std::uint32_t purityCompressHigh;
    float ptLml;
    float ptLmlR;
    float ptLmlG;
    float ptLmlB;
    float ptLmh;
    float ptLmhR;
    float ptLmhB;

    std::uint32_t midPurity;
    std::uint32_t midPurityLow;
    float ptmLow;
    float ptmLowStrength;
    float ptmLowExponent;
    std::uint32_t midPurityHigh;
    float ptmHigh;
    float ptmHighStrength;
    float ptmHighExponent;

    float p3ToXyz[9];
    std::uint32_t neutralCat;
    float neutralToD65[9];
    std::uint32_t whiteCat;
    float whiteCatMatrix[9];
    float xyzToDisplay[9];
    float cwpExponent;
    float cwpNorm;

    std::uint32_t postBrilliance;
    float brlp;
    float brlpR;
    float brlpG;
    float brlpB;

    std::uint32_t puritySoftclip;
    float ptlC;
    float ptlM;
    float ptlY;
    float ptlCLimit;
    float ptlMLimit;
    float ptlYLimit;

    std::uint32_t p3Limited;
    float p3ToRec2020[9];
    std::uint32_t clamp;

    std::uint32_t encode;
    std::uint32_t encoding;
    float inversePower;

    std::uint32_t overlay;
    std::uint32_t overlayPq;
    float overlayInverseScale;
    float overlayWidth;
    float overlayHeight;
    float overlayTopRow;
};

// opendrt.slang's kODBakedWords.
constexpr int kGpuBakedWords = 152;
static_assert(sizeof(GpuBaked) == kGpuBakedWords * 4, "GpuBaked must be packed 32-bit words");
static_assert(std::is_trivially_copyable<GpuBaked>::value, "GpuBaked is uploaded as bytes");

GpuBaked packForGpu(const Baked& baked);
} // namespace OpenDRT

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Color_OpenDRT_h
