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

#include "ODTOpenDRT.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <string>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Project.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/UndoRecorder.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

#ifdef NATRON_HAVE_GPU
// The parameter block of OpenDRTOp in odtopendrt.slang.
struct ODTOpenDRTGpuParams {
    OpenDRT::GpuBaked baked;
    // The output format's origin in pixels at the render scale, subtracted from the pixel
    // position as row() does.
    int32_t originX;
    int32_t originY;
};

static_assert(sizeof(ODTOpenDRTGpuParams) == (OpenDRT::kGpuBakedWords + 2) * 4, "must match OpenDRTOp in odtopendrt.slang");
#endif

enum class ControlKind {
    Float,
    Bool,
    Choice,
};

enum class Section {
    Input,
    Display,
    Tonescale,
    Purity,
    Brilliance,
    HueShift,
};

enum class Menu {
    None,
    InputGamut,
    InputTransfer,
    CreativeWhite,
    Surround,
    DisplayGamut,
    DisplayEotf,
};

struct Control {
    ControlKind kind;
    Section section;
    const char* name;
    const char* label;
    float OpenDRT::Settings::* number;
    bool OpenDRT::Settings::* toggle;
    Menu menu;
    double displayMin;
    double displayMax;
    double increment;
    int decimals;
    // Keeps the next control on the same line, as an enable switch shares the line of the first
    // control it enables.
    bool sameLine;
    const char* hint;
};

// The ranges are the DCTL's slider ranges, as display ranges only: a value typed outside one
// renders as the DCTL's formulas give it.
const Control kControls[] = {
    { ControlKind::Choice, Section::Input, "inputGamut", "Input Gamut", nullptr, nullptr, Menu::InputGamut, 0., 0., 0., 0, false,
      "The gamut of the input image. XYZ is taken as D65-relative CIE XYZ, with no chromatic adaptation." },
    { ControlKind::Choice, Section::Input, "inputTransferFunction", "Input Transfer Function", nullptr, nullptr, Menu::InputTransfer, 0., 0., 0., 0, false,
      "The transfer function of the input image, decoded to scene linear before the rendering. Linear leaves the input as it is." },
    { ControlKind::Choice, Section::Display, "displayGamut", "Display Gamut", nullptr, nullptr, Menu::DisplayGamut, 0., 0., 0., 0, false,
      "The Gamut of the display device. Usually Rec.709 for SDR and either Rec.2020 (P3 Limited) for Rec.2100 / HDR10 or P3D65 for Dolby Vision." },
    { ControlKind::Choice, Section::Display, "displayEOTF", "Display EOTF", nullptr, nullptr, Menu::DisplayEotf, 0., 0., 0., 0, false,
      "The Transfer Function of the display device." },
    { ControlKind::Bool, Section::Display, "clamp", "Clamp", nullptr, &OpenDRT::Settings::clamp, Menu::None, 0., 0., 0., 0, true,
      "Clamp the final image into the final range supported by the display device." },
    { ControlKind::Bool, Section::Display, "tonescaleOverlay", "Tonescale Overlay", nullptr, &OpenDRT::Settings::tonescaleOverlay, Menu::None, 0., 0., 0., 0, false,
      "Draws a visualization of the tonescale curve. A semi-log plot over ~ -0.005 to 128, with display encoding added." },
    { ControlKind::Float, Section::Tonescale, "displayPeakLuminance", "Display Peak Luminance", &OpenDRT::Settings::displayPeakLuminance, nullptr, Menu::None, 100.0, 1000.0, 1.0, 2, false,
      "Peak display luminance in nits. In SDR, the max value stays pinned at 1.0. In HDR, the max value is adjusted to match peak luminance in the HDR container." },
    { ControlKind::Float, Section::Tonescale, "HDRGreyBoost", "HDR Grey Boost", &OpenDRT::Settings::hdrGreyBoost, nullptr, Menu::None, 0.0, 1.0, 0.001, 3, false,
      "Amount of stops to boost Grey Luminance, per stop of exposure increase of Peak Luminance. For example, if HDR Grey Boost is 0.1, middle grey will be boosted by 0.1 stops per stop of Peak Luminance increase." },
    { ControlKind::Float, Section::Tonescale, "HDRPurity", "HDR Purity", &OpenDRT::Settings::hdrPurity, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "How much to affect purity compression and hue shift as Peak Luminance increases. A value of 0.0 will keep the purity compression and hue shift behavior the same for SDR and HDR. A value of 1.0 will preserve more purity as peak luminance increases (at the risk of gradient disruptions in high purity high intensity light sources), and will reduce hue shift amount in highlights." },
    { ControlKind::Float, Section::Tonescale, "displayGreyLuminance", "Display Grey Luminance", &OpenDRT::Settings::displayGreyLuminance, nullptr, Menu::None, 3.0, 25.0, 0.1, 2, false,
      "Display luminance for middle grey (0.18) in nits. Sets the target value for middle grey within the available luminance range of the display device." },
    { ControlKind::Float, Section::Tonescale, "contrast", "Contrast", &OpenDRT::Settings::contrast, nullptr, Menu::None, 1.0, 2.0, 0.01, 2, false,
      "Adjusts contrast or slope. A constrained power function applied in display linear." },
    { ControlKind::Float, Section::Tonescale, "shoulderClip", "Shoulder Clip", &OpenDRT::Settings::shoulderClip, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Unitless control for the scene-linear value at which the tonescale system crosses the peak display linear value (1.0) and clips. This is not an exact constraint in order to keep the system simple, but corresponds to roughly 16 at Shoulder Clip = 0 and 1024 at Shoulder Clip = 1" },
    { ControlKind::Float, Section::Tonescale, "toe", "Toe", &OpenDRT::Settings::toe, nullptr, Menu::None, 0.0, 0.1, 0.001, 3, false,
      "Quadratic toe compression. Strongly compresses deep shadows. Helpful to have some amount to smooth the transition into display minimum. Higher values with a strong positive Offset also valid. Similar to common camera DRT tonescale strategies." },
    { ControlKind::Float, Section::Tonescale, "offset", "Offset", &OpenDRT::Settings::offset, nullptr, Menu::None, 0.0, 0.02, 0.0002, 4, false,
      "Pre-tonescale scene-linear offset. If 0.0, scene-linear 0.0 maps to display-linear 0.0 through the tonescale system. Many camera imaging pipelines apply a negative offset to set the average of shadow grain at 0.0. A positive Offset can be desireable to compensate for this and increase detail in shadows, in addition to being aesthetically desireable. Offset should NOT be a negative number (Looking at you ACES 1.x)" },
    { ControlKind::Bool, Section::Tonescale, "enableContrastHigh", "Enable Contrast High", nullptr, &OpenDRT::Settings::enableContrastHigh, Menu::None, 0., 0., 0., 0, true,
      "Contrast High allows control of the upper section of the tonescale function. Off by default, but can be useful if a stronger highlight contrast, or a softer highlight rolloff behavior is desired." },
    { ControlKind::Float, Section::Tonescale, "contrastHigh", "Contrast High", &OpenDRT::Settings::contrastHigh, nullptr, Menu::None, -1.0, 1.0, 0.02, 2, false,
      "Amount adjust highlights. Positive values increase highlight exposure, negative values decrease. 0 has no effect." },
    { ControlKind::Float, Section::Tonescale, "contrastHighPivot", "Contrast High Pivot", &OpenDRT::Settings::contrastHighPivot, nullptr, Menu::None, 0.0, 4.0, 0.04, 2, false,
      "Amount of stops above middle grey (0.18) to start the adjustment." },
    { ControlKind::Float, Section::Tonescale, "contrastHighStrength", "Contrast High Strength", &OpenDRT::Settings::contrastHighStrength, nullptr, Menu::None, 0.0, 4.0, 0.04, 2, false,
      "How quickly above the Contrast High Pivot the effect begins." },
    { ControlKind::Bool, Section::Tonescale, "enableContrastLow", "Enable Contrast Low", nullptr, &OpenDRT::Settings::enableContrastLow, Menu::None, 0., 0., 0., 0, true,
      "Contrast Low adds contrast to the midtones and shadows. Middle grey (0.18) is un-changed through the adjustment." },
    { ControlKind::Float, Section::Tonescale, "contrastLow", "Contrast Low", &OpenDRT::Settings::contrastLow, nullptr, Menu::None, 0.0, 3.0, 0.03, 2, false,
      "Amount of contrast to add. 0.0 has no effect. 1.0 will expose down by 1 stop at the origin (0,0)" },
    { ControlKind::Float, Section::Tonescale, "contrastLowWidth", "Contrast Low Width", &OpenDRT::Settings::contrastLowWidth, nullptr, Menu::None, 0.0, 2.0, 0.02, 2, false,
      "The width of the adjustment. Width below 0.5 will mostly affect values between 0 and middle grey. Values above 0.5 will increasingly start to increase highlight contrast, which could be desired or not depending on what you are trying to do." },
    { ControlKind::Choice, Section::Tonescale, "creativeWhite", "Creative White", nullptr, nullptr, Menu::CreativeWhite, 0., 0., 0., 0, true,
      "Set the creative whitepoint of the display peak luminance. With D65 all channels are equal. With D50, the peak luminance value will match a D50 whitepoint. This can be creatively desireable. This adjustment is applied post-tonescale." },
    { ControlKind::Float, Section::Tonescale, "creativeWhiteLimit", "Creative White Limit", &OpenDRT::Settings::creativeWhiteLimit, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Limit the intensity range affected by the Creative Whitepoint. At 0.0, the entire intensity range is affected. As the limit is decreased, more of midtones and shadows are kept neutral. It can be creatively desireable to keep midtones more neutral while shifting highlights warmer for example." },
    { ControlKind::Choice, Section::Tonescale, "surround", "Surround", nullptr, nullptr, Menu::Surround, 0., 0., 0., 0, false,
      "OpenDRT includes a simple surround compensation model. DCI cinema presets use dark surround. Rec.1886 uses dim surround. And sRGB Display uses bright surround. This functionality should provide a better perceptual match between viewing environments." },
    { ControlKind::Float, Section::Purity, "renderSpaceStrength", "Render Space Strength", &OpenDRT::Settings::renderSpaceStrength, nullptr, Menu::None, 0.0, 0.6, 0.006, 3, false,
      "Render space is the encoding in which the RGB Ratios are taken. Strength controls how much to desaturate from P3 gamut. Creatively, the more you desaturate, the more brilliance is increased in the resulting image. To be used with caution as this affects every other aspect of the image rendering." },
    { ControlKind::Float, Section::Purity, "renderSpaceWeightR", "Render Space Weight R", &OpenDRT::Settings::renderSpaceWeightR, nullptr, Menu::None, 0.0, 0.8, 0.008, 3, false,
      "The Red weight of the Render Space Strength. Modify with caution as this affects every other part of the image rendering." },
    { ControlKind::Float, Section::Purity, "renderSpaceWeightB", "Render Space Weight B", &OpenDRT::Settings::renderSpaceWeightB, nullptr, Menu::None, 0.0, 0.8, 0.008, 3, false,
      "The Blue weight of the Render Space Strength. Modify with caution as this affects every other part of the image rendering." },
    { ControlKind::Bool, Section::Purity, "enablePurityCompressHigh", "Enable Purity Compress High", nullptr, &OpenDRT::Settings::enablePurityCompressHigh, Menu::None, 0., 0., 0., 0, true,
      "Compresses purity as intensity increases. Bare minimum functionality for a picture formation." },
    { ControlKind::Float, Section::Purity, "purityLimitLow", "Purity Limit Low", &OpenDRT::Settings::purityLimitLow, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Limit the strength of purity compression as intensity decreases, for all hue angles. A higher value will compress purity less in midtones and shadows." },
    { ControlKind::Float, Section::Purity, "purityLimitLowR", "Purity Limit Low R", &OpenDRT::Settings::purityLimitLowR, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Limit the strength of purity compression as intensity decreases, for reds. A higher value will compress purity less in midtones and shadows." },
    { ControlKind::Float, Section::Purity, "purityLimitLowG", "Purity Limit Low G", &OpenDRT::Settings::purityLimitLowG, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Limit the strength of purity compression as intensity decreases, for all greens. A higher value will compress purity less in midtones and shadows." },
    { ControlKind::Float, Section::Purity, "purityLimitLowB", "Purity Limit Low B", &OpenDRT::Settings::purityLimitLowB, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Limit the strength of purity compression as intensity decreases, for blues. A higher value will compress purity less in midtones and shadows." },
    { ControlKind::Float, Section::Purity, "purityLimitHigh", "Purity Limit High", &OpenDRT::Settings::purityLimitHigh, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Limit the strength of purity compression as intensity increases. Can be helpful to keep some color in high intensity high purity light sources. Use with caution as this can cause gradient disruptions." },
    { ControlKind::Float, Section::Purity, "purityLimitHighR", "Purity Limit High R", &OpenDRT::Settings::purityLimitHighR, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Limit the strength of red purity compression as intensity increases. Can be helpful to keep some color in high intensity fire and pure red light sources. Use with caution as this can cause gradient disruptions." },
    { ControlKind::Float, Section::Purity, "purityLimitHighB", "Purity Limit High B", &OpenDRT::Settings::purityLimitHighB, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Limit the strength of blue purity compression as intensity increases. Can be helpful to keep some color in high intensity pure blue light sources. Use with caution as this can cause gradient disruptions." },
    { ControlKind::Bool, Section::Purity, "enablePuritySoftclip", "Enable Purity Softclip", nullptr, &OpenDRT::Settings::enablePuritySoftclip, Menu::None, 0., 0., 0., 0, true,
      "Purity Softclip increases tonality and smoothness in extremely pure input values that can not be adequately compressed into the display-referred gamut volume. The algorithm is tuned for common camera observer colorimetry sources." },
    { ControlKind::Float, Section::Purity, "puritySoftclipC", "Purity Softclip C", &OpenDRT::Settings::puritySoftclipC, nullptr, Menu::None, 0.0, 0.25, 0.0025, 4, false,
      "Purity Softclip strength for Cyan." },
    { ControlKind::Float, Section::Purity, "puritySoftclipM", "Purity Softclip M", &OpenDRT::Settings::puritySoftclipM, nullptr, Menu::None, 0.0, 0.25, 0.0025, 4, false,
      "Purity Softclip strength for Magenta." },
    { ControlKind::Float, Section::Purity, "puritySoftclipY", "Purity Softclip Y", &OpenDRT::Settings::puritySoftclipY, nullptr, Menu::None, 0.0, 0.25, 0.0025, 4, false,
      "Purity Softclip strength for Yellow." },
    { ControlKind::Bool, Section::Purity, "enableMidPurity", "Enable Mid Purity", nullptr, &OpenDRT::Settings::enableMidPurity, Menu::None, 0., 0., 0., 0, true,
      "The Mid Purity module adjusts mid-range purity of midtones and highlights. Without this module enabled, it is likely that midtones will not appear colorful enough, and highlights will appear too colorful resulting in chaulky pasty looking images especially in yellows and cyans." },
    { ControlKind::Float, Section::Purity, "midPurityLow", "Mid Purity Low", &OpenDRT::Settings::midPurityLow, nullptr, Menu::None, 0.0, 2.0, 0.02, 2, false,
      "Amount to increase purity of midtones and shadows in mid-range purity areas. A value of 0.0 will have no effect. A value of 1.0 is the maximum possible value while preserving smoothness." },
    { ControlKind::Float, Section::Purity, "midPurityLowRange", "Mid Purity Low Range", &OpenDRT::Settings::midPurityLowRange, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "The strength of the Mid Purity Low adjustment. Higher values affect more of the luminance range." },
    { ControlKind::Float, Section::Purity, "midPurityLowStrength", "Mid Purity Low Strength", &OpenDRT::Settings::midPurityLowStrength, nullptr, Menu::None, 0.1, 1.0, 0.01, 2, false,
      "The strength of the Mid Purity Low adjustment. Higher values affect more of the purity range." },
    { ControlKind::Float, Section::Purity, "midPurityHigh", "Mid Purity High", &OpenDRT::Settings::midPurityHigh, nullptr, Menu::None, -0.9, 0.0, 0.01, 2, false,
      "Amount to decrease purity of upper midtones and highlights in mid-range purity areas. A value of 0.0 will have no effect. A value of 1.0 is the maximum possible value while preserving smoothness." },
    { ControlKind::Float, Section::Purity, "midPurityHighRange", "Mid Purity High Range", &OpenDRT::Settings::midPurityHighRange, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "The strength of the Mid Purity High adjustment. Higher values affect more of the luminance range." },
    { ControlKind::Float, Section::Purity, "midPurityHighStrength", "Mid Purity High Strength", &OpenDRT::Settings::midPurityHighStrength, nullptr, Menu::None, 0.1, 1.0, 0.01, 2, false,
      "The strength of the Mid Purity High adjustment. Higher values affect more of the purity range." },
    { ControlKind::Bool, Section::Brilliance, "enableBrilliance", "Enable Brilliance", nullptr, &OpenDRT::Settings::enableBrilliance, Menu::None, 0., 0., 0., 0, true,
      "Brilliance scales the intensity of more pure stimuli. The brilliance module is applied before the tonescale is taken for purity compression. This means that if you darken reds with this adjustment, the purity compression will also be reduced. This behavior is natural and smooth." },
    { ControlKind::Float, Section::Brilliance, "brilliance", "Brilliance", &OpenDRT::Settings::brilliance, nullptr, Menu::None, -6.0, 2.0, 0.08, 2, false,
      "Global intensity scale of high-purity stimuli." },
    { ControlKind::Float, Section::Brilliance, "brillianceR", "Brilliance R", &OpenDRT::Settings::brillianceR, nullptr, Menu::None, -6.0, 2.0, 0.08, 2, false,
      "Scale intensity of high-purity reds." },
    { ControlKind::Float, Section::Brilliance, "brillianceG", "Brilliance G", &OpenDRT::Settings::brillianceG, nullptr, Menu::None, -6.0, 2.0, 0.08, 2, false,
      "Scale intensity of high-purity greens." },
    { ControlKind::Float, Section::Brilliance, "brillianceB", "Brilliance B", &OpenDRT::Settings::brillianceB, nullptr, Menu::None, -6.0, 2.0, 0.08, 2, false,
      "Scale intensity of high-purity blues." },
    { ControlKind::Float, Section::Brilliance, "brillianceRange", "Brilliance Range", &OpenDRT::Settings::brillianceRange, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "As Brilliance Range is increased, the brilliance adjustments affect more the low intensity values of the image data." },
    { ControlKind::Float, Section::Brilliance, "brillianceStrength", "Brilliance Strength", &OpenDRT::Settings::brillianceStrength, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "As Brilliance Strength is increased, the brilliance adjustments affect more the low purity values of the image data." },
    { ControlKind::Bool, Section::Brilliance, "enablePostBrilliance", "Enable Post Brilliance", nullptr, &OpenDRT::Settings::enablePostBrilliance, Menu::None, 0., 0., 0., 0, true,
      "Post Brilliance scales the intensity of more pure stimuli after purity compression hue shifts have been applied. With the OpenDRT algorithm it is possible to get high intensity high purity values going out of the top of the display-referred gamut volume, which can cause discontinuities in gradients, especially on the RGB primaries. This module can help compensate for this." },
    { ControlKind::Float, Section::Brilliance, "brilliancePost", "Brilliance Post", &OpenDRT::Settings::brilliancePost, nullptr, Menu::None, -1.0, 0.0, 0.01, 2, false,
      "Global post purity compression brilliance adjustment" },
    { ControlKind::Float, Section::Brilliance, "postBrillianceR", "Post Brilliance R", &OpenDRT::Settings::postBrillianceR, nullptr, Menu::None, -3.0, 0.0, 0.03, 2, false,
      "Scale intensity of high-purity red, post purity compression. This can help reduce rings or halos around high purity light sources." },
    { ControlKind::Float, Section::Brilliance, "postBrillianceG", "Post Brilliance G", &OpenDRT::Settings::postBrillianceG, nullptr, Menu::None, -3.0, 0.0, 0.03, 2, false,
      "Scale intensity of high-purity green, post purity compression. This can help reduce rings or halos around high purity light sources." },
    { ControlKind::Float, Section::Brilliance, "postBrillianceB", "Post Brilliance B", &OpenDRT::Settings::postBrillianceB, nullptr, Menu::None, -3.0, 0.0, 0.03, 2, false,
      "Scale intensity of high-purity blue, post purity compression. This can help reduce rings or halos around high purity light sources." },
    { ControlKind::Bool, Section::HueShift, "enableHueContrast", "Enable Hue Contrast", nullptr, &OpenDRT::Settings::enableHueContrast, Menu::None, 0., 0., 0., 0, true,
      "Hue Contrast compresses hue angle towards the primary at the bottom end and expands the hue angle towards the secondary as intensity increases. It also increases purity as it compresses, and decreases purity as it expands. This leads to a nice creatively controllable simulation of this effect from per-channel tonescales. For OpenDRT we only keep the red hue angle control since it is the most useful." },
    { ControlKind::Float, Section::HueShift, "hueContrastR", "Hue Contrast R", &OpenDRT::Settings::hueContrastR, nullptr, Menu::None, 0.0, 2.0, 0.02, 2, false,
      "Amount to increase Hue Contrast at the red hue angle." },
    { ControlKind::Float, Section::HueShift, "hueContrastRRange", "Hue Contrast R Range", &OpenDRT::Settings::hueContrastRRange, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Hue contrast range control: determines where over the intensity range the hue contrast affects. Higher values place the crossover point higher in the intensity range." },
    { ControlKind::Bool, Section::HueShift, "enableHueshiftRGB", "Enable Hueshift RGB", nullptr, &OpenDRT::Settings::enableHueshiftRgb, Menu::None, 0., 0., 0., 0, true,
      "Hue Shift RGB adds hue distortion to the red green and blue primary hue angles as intensity increases. By default OpenDRT will compress purity in a straight line in RGB/Chromaticity space. This can lead to perceived hue shifts due to the Abney Effect, for example a pure blue will perceptually shift towards purple as it desaturates. To compensate for this, and to use as a creative tool, this module allows creative control over the path that red green and blue hue angles take as their purity is compressed." },
    { ControlKind::Float, Section::HueShift, "hueshiftR", "Hueshift R", &OpenDRT::Settings::hueshiftR, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Amount to distort the red hue angle towards yellow as intensity increases." },
    { ControlKind::Float, Section::HueShift, "hueshiftRRange", "Hueshift R Range", &OpenDRT::Settings::hueshiftRRange, nullptr, Menu::None, 0.0, 2.0, 0.02, 2, false,
      "Range of the red hueshift: higher values affect more of the lower intensity range." },
    { ControlKind::Float, Section::HueShift, "hueshiftG", "Hueshift G", &OpenDRT::Settings::hueshiftG, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Amount to distort the green hue angle towards yellow as intensity increases." },
    { ControlKind::Float, Section::HueShift, "hueshiftGRange", "Hueshift G Range", &OpenDRT::Settings::hueshiftGRange, nullptr, Menu::None, 0.0, 2.0, 0.02, 2, false,
      "Range of the green hueshift: higher values affect more of the lower intensity range." },
    { ControlKind::Float, Section::HueShift, "hueshiftB", "Hueshift B", &OpenDRT::Settings::hueshiftB, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Amount to distort the blue hue angle towards cyan as intensity increases." },
    { ControlKind::Float, Section::HueShift, "hueshiftBRange", "Hueshift B Range", &OpenDRT::Settings::hueshiftBRange, nullptr, Menu::None, 0.0, 4.0, 0.02, 2, false,
      "Range of the blue hueshift: higher values affect more of the lower intensity range." },
    { ControlKind::Bool, Section::HueShift, "enableHueshiftCMY", "Enable Hueshift CMY", nullptr, &OpenDRT::Settings::enableHueshiftCmy, Menu::None, 0., 0., 0., 0, true,
      "Hue Shift CMY adds hue distortion to the cyan magenta and yellow secondary hue angles as intensity decreases. This module allows some very minimal adjustments of secondary hue angles as a creative tool." },
    { ControlKind::Float, Section::HueShift, "hueshiftC", "Hueshift C", &OpenDRT::Settings::hueshiftC, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Amount to distort the cyan hue angle towards blue as intensity decreases." },
    { ControlKind::Float, Section::HueShift, "hueshiftCRange", "Hueshift C Range", &OpenDRT::Settings::hueshiftCRange, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Range of the cyan hueshift: higher values affect more of the upper intensity range." },
    { ControlKind::Float, Section::HueShift, "hueshiftM", "Hueshift M", &OpenDRT::Settings::hueshiftM, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Amount to distort the magenta hue angle towards blue as intensity decreases." },
    { ControlKind::Float, Section::HueShift, "hueshiftMRange", "Hueshift M Range", &OpenDRT::Settings::hueshiftMRange, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Range of the magenta hueshift: higher values affect more of the upper intensity range." },
    { ControlKind::Float, Section::HueShift, "hueshiftY", "Hueshift Y", &OpenDRT::Settings::hueshiftY, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Amount to distort the yellow hue angle towards red as intensity decreases." },
    { ControlKind::Float, Section::HueShift, "hueshiftYRange", "Hueshift Y Range", &OpenDRT::Settings::hueshiftYRange, nullptr, Menu::None, 0.0, 1.0, 0.01, 2, false,
      "Range of the yellow hueshift: higher values affect more of the upper intensity range." },
};
constexpr int kControlCount = (int)std::size(kControls);

struct MenuEntry {
    const char* id;
    const char* label;
};

const MenuEntry kLookPresetOptions[] = {
    { "look0", "Standard" },
    { "look1", "Arriba" },
    { "look2", "Sylvan" },
    { "look3", "Colorful" },
    { "look4", "Aery" },
    { "look5", "Dystopic" },
    { "look6", "Umbra" },
    { "look7", "Base" },
};

const MenuEntry kInputGamutOptions[] = {
    { "i_xyz", "XYZ" },
    { "i_ap0", "ACES 2065-1" },
    { "i_ap1", "ACEScg" },
    { "i_p3d65", "P3D65" },
    { "i_rec2020", "Rec.2020" },
    { "i_rec709", "Rec.709" },
    { "i_awg3", "Arri Wide Gamut 3" },
    { "i_awg4", "Arri Wide Gamut 4" },
    { "i_rwg", "Red Wide Gamut RGB" },
    { "i_sgamut3", "Sony SGamut3" },
    { "i_sgamut3cine", "Sony SGamut3Cine" },
    { "i_vgamut", "Panasonic V-Gamut" },
    { "i_egamut", "Filmlight E-Gamut" },
    { "i_egamut2", "Filmlight E-Gamut2" },
    { "i_davinciwg", "DaVinci Wide Gamut" },
};

const MenuEntry kInputTransferOptions[] = {
    { "ioetf_linear", "Linear" },
    { "ioetf_davinci_intermediate", "Davinci Intermediate" },
    { "ioetf_filmlight_tlog", "Filmlight T-Log" },
    { "ioetf_acescct", "ACEScct" },
    { "ioetf_arri_logc3", "Arri LogC3" },
    { "ioetf_arri_logc4", "Arri LogC4" },
    { "ioetf_redlog3g10", "RedLog3G10" },
    { "ioetf_panasonic_vlog", "Panasonic V-Log" },
    { "ioetf_sony_slog3", "Sony S-Log3" },
    { "ioetf_fuji_flog", "Fuji F-Log2" },
};

const MenuEntry kCreativeWhiteOptions[] = {
    { "_cwp0", "D93" },
    { "_cwp1", "D75" },
    { "_cwp2", "D65" },
    { "_cwp3", "D60" },
    { "_cwp4", "D55" },
    { "_cwp5", "D50" },
};

const MenuEntry kSurroundOptions[] = {
    { "_Dark", "Dark" },
    { "_Dim", "Dim" },
    { "_Bright", "Bright" },
};

const MenuEntry kDisplayGamutOptions[] = {
    { "Rec709", "Rec.709" },
    { "P3D65", "P3-D65" },
    { "Rec2020", "Rec.2020 (P3 Limited)" },
    { "P3D60", "P3-D60" },
    { "P3DCI", "P3-DCI" },
    { "XYZ", "XYZ" },
};

const MenuEntry kDisplayEotfOptions[] = {
    { "eotf0", "Linear" },
    { "eotf1", "2.2 Power sRGB Display" },
    { "eotf2", "2.4 Power Rec.1886" },
    { "eotf3", "2.6 Power DCI" },
    { "eotf4", "ST 2084 PQ" },
    { "eotf5", "HLG" },
};

const MenuEntry kTonescalePresetOptions[] = {
    { "tsprst1", "Low Contrast" },
    { "tsprst2", "Medium Contrast" },
    { "tsprst3", "High Contrast" },
    { "tsprst4", "Arriba Tonescale" },
    { "tsprst5", "Sylvan Tonescale" },
    { "tsprst6", "Colorful Tonescale" },
    { "tsprst7", "Aery Tonescale" },
    { "tsprst8", "Dystopic Tonescale" },
    { "tsprst9", "Umbra Tonescale" },
    { "tsprst10", "ACES-1.x" },
    { "tsprst11", "ACES-2.0" },
    { "tsprst12", "Marvelous Tonescape" },
    { "tsprst13", "DaGrinchi ToneGroan" },
};

const MenuEntry kDisplayEncodingPresetOptions[] = {
    { "rec1886", "Rec.1886 - 2.4 Power / Rec.709" },
    { "srgb", "sRGB Display - 2.2 Power / Rec.709" },
    { "displayp3", "Display P3 - 2.2 Power / P3-D65" },
    { "p3d60", "DCI - 2.6 Power / P3-D60" },
    { "p3dci", "DCI - 2.6 Power / P3-DCI" },
    { "xyz", "DCI - 2.6 Power / XYZ" },
    { "rec2100pq", "Rec.2100 - PQ / Rec.2020 (P3 Limited)" },
    { "rec2100hlg", "Rec.2100 - HLG / Rec.2020 (P3 Limited)" },
    { "dolbypq", "Dolby - PQ / P3-D65" },
};

static_assert((int)std::size(kLookPresetOptions) == OpenDRT::kLookPresetCount);
static_assert((int)std::size(kTonescalePresetOptions) == OpenDRT::kTonescalePresetCount);
static_assert((int)std::size(kDisplayEncodingPresetOptions) == OpenDRT::kDisplayEncodingPresetCount);
static_assert((int)std::size(kInputGamutOptions) == OpenDRT::kInputGamutCount);
static_assert((int)std::size(kInputTransferOptions) == OpenDRT::kInputTransferCount);
static_assert((int)std::size(kCreativeWhiteOptions) == OpenDRT::kCreativeWhiteCount);
static_assert((int)std::size(kSurroundOptions) == OpenDRT::kSurroundCount);
static_assert((int)std::size(kDisplayGamutOptions) == OpenDRT::kDisplayGamutCount);
static_assert((int)std::size(kDisplayEotfOptions) == OpenDRT::kDisplayEotfCount);

template <std::size_t N>
std::vector<ChoiceOption>
choiceOptions(const MenuEntry (&entries)[N])
{
    std::vector<ChoiceOption> options;
    for (const MenuEntry& entry : entries) {
        options.push_back(ChoiceOption(entry.id, entry.label, std::string()));
    }

    return options;
}

std::vector<ChoiceOption>
menuOptions(Menu menu)
{
    switch (menu) {
    case Menu::InputGamut:
        return choiceOptions(kInputGamutOptions);
    case Menu::InputTransfer:
        return choiceOptions(kInputTransferOptions);
    case Menu::CreativeWhite:
        return choiceOptions(kCreativeWhiteOptions);
    case Menu::Surround:
        return choiceOptions(kSurroundOptions);
    case Menu::DisplayGamut:
        return choiceOptions(kDisplayGamutOptions);
    case Menu::DisplayEotf:
        return choiceOptions(kDisplayEotfOptions);
    case Menu::None:
        break;
    }

    return std::vector<ChoiceOption>();
}

int
menuValue(const OpenDRT::Settings& s,
          Menu menu)
{
    switch (menu) {
    case Menu::InputGamut:
        return static_cast<int>(s.inputGamut);
    case Menu::InputTransfer:
        return static_cast<int>(s.inputTransferFunction);
    case Menu::CreativeWhite:
        return static_cast<int>(s.creativeWhite);
    case Menu::Surround:
        return static_cast<int>(s.surround);
    case Menu::DisplayGamut:
        return static_cast<int>(s.displayGamut);
    case Menu::DisplayEotf:
        return static_cast<int>(s.displayEotf);
    case Menu::None:
        break;
    }

    return 0;
}

template <typename E>
E
enumAt(int index,
       int count)
{
    return static_cast<E>(std::clamp(index, 0, count - 1));
}

void
setMenuValue(OpenDRT::Settings& s,
             Menu menu,
             int index)
{
    switch (menu) {
    case Menu::InputGamut:
        s.inputGamut = enumAt<OpenDRT::InputGamut>(index, OpenDRT::kInputGamutCount);
        break;
    case Menu::InputTransfer:
        s.inputTransferFunction = enumAt<OpenDRT::InputTransfer>(index, OpenDRT::kInputTransferCount);
        break;
    case Menu::CreativeWhite:
        s.creativeWhite = enumAt<OpenDRT::CreativeWhite>(index, OpenDRT::kCreativeWhiteCount);
        break;
    case Menu::Surround:
        s.surround = enumAt<OpenDRT::Surround>(index, OpenDRT::kSurroundCount);
        break;
    case Menu::DisplayGamut:
        s.displayGamut = enumAt<OpenDRT::DisplayGamut>(index, OpenDRT::kDisplayGamutCount);
        break;
    case Menu::DisplayEotf:
        s.displayEotf = enumAt<OpenDRT::DisplayEotf>(index, OpenDRT::kDisplayEotfCount);
        break;
    case Menu::None:
        break;
    }
}

bool
sameControls(const OpenDRT::Settings& a,
             const OpenDRT::Settings& b)
{
    for (const Control& c : kControls) {
        switch (c.kind) {
        case ControlKind::Float:
            if (a.*c.number != b.*c.number) {
                return false;
            }
            break;
        case ControlKind::Bool:
            if (a.*c.toggle != b.*c.toggle) {
                return false;
            }
            break;
        case ControlKind::Choice:
            if (menuValue(a, c.menu) != menuValue(b, c.menu)) {
                return false;
            }
            break;
        }
    }

    return true;
}

KnobGroupPtr
addTab(KnobHolder* holder,
       const KnobPagePtr& page,
       const char* name,
       const char* label,
       const char* hint)
{
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(holder, EffectInstance::tr(label).toStdString());

    group->setName(name);
    group->setHintToolTip(EffectInstance::tr(hint).toStdString());
    group->setAsTab();
    page->addKnob(group);

    return group;
}

void
addSeparator(KnobHolder* holder,
             const KnobPagePtr& page,
             const char* name,
             const char* label)
{
    KnobSeparatorPtr separator = AppManager::createKnob<KnobSeparator>(holder, EffectInstance::tr(label).toStdString(), 1, false);

    separator->setName(name);
    page->addKnob(separator);
}

KnobChoicePtr
addPresetMenu(KnobHolder* holder,
              const KnobPagePtr& page,
              const char* name,
              const char* label,
              const char* hint,
              const std::vector<ChoiceOption>& options,
              int defaultIndex)
{
    KnobChoicePtr choice = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr(label).toStdString());

    choice->setName(name);
    choice->setHintToolTip(EffectInstance::tr(hint).toStdString());
    choice->populateChoices(options);
    choice->setDefaultValue(defaultIndex);
    choice->setAnimationEnabled(false);
    // A pick is copied into the controls, which are what renders.
    choice->setHashExempt(true);
    page->addKnob(choice);

    return choice;
}

class FlagGuard {
public:
    explicit FlagGuard(bool& flag)
        : _flag(flag)
    {
        _flag = true;
    }

    ~FlagGuard()
    {
        _flag = false;
    }

private:
    FlagGuard(const FlagGuard&) = delete;
    FlagGuard& operator=(const FlagGuard&) = delete;

    bool& _flag;
};

} // anonymous namespace

void
ODTOpenDRTOp::createKnobs(KnobHolder* holder,
                          const KnobPagePtr& page)
{
    effect = dynamic_cast<EffectInstance*>(holder);
    const OpenDRT::Settings defaults;

    addSeparator(holder, page, "presetsSeparator", "Presets");
    {
        KnobChoicePtr knob = addPresetMenu(holder,
                                           page,
                                           kODTOpenDRTParamLookPreset,
                                           "Look Preset",
                                           "Choose a preset look. STANDARD: A minimal smooth starting look with natural color rendition and minimal adjustments to create an aesthetically pleasing image. ARRIBA: A minimal smooth look with slightly stronger saturation and a soft rolloff in shadows similar to typical camera manufacturer picture formation approaches. SYLVAN: A smooth starting look with slightly stronger contrast and stronger hue distortions which may be preferential for skin. COLORFUL: A low contrast saturated bright look. Might be a good fit for animation. AERY: A low contrast look with cool highlights and more pure color rendered quite bright. It features strong desaturation near the grey axis, and darkening of only the most pure colors. DYSTOPIC: A high contrast look with very low saturation and strong filmish hue distortions. UMBRA: A dark moody cinematic look. Features low shadow contrast, warm whites, strong filmic hue distortions, cyan blues, and more saturated colors that render very dark. Works well with a Display Peak Luminance of 200 nits or above. BASE: Only the base components of the OpenDRT image rendering. Practically no preferential adjustements (This absolutely does not mean 'no look'! All picture formations have a look whether good or bad. This preset falls under the latter category). Purity compression is mostly RGB Ratio Preserving / chromaticity-linear and very minimal. Mid-range high purity is very strong. A good starting point for further look development if absolute control is required (DO NOT UNDERESTIMATE the peril and complexity of this undertaking).",
                                           choiceOptions(kLookPresetOptions),
                                           static_cast<int>(OpenDRT::LookPreset::Standard));
        knob->setAddNewLine(false);
        lookPreset = knob;
    }
    {
        KnobStringPtr knob = AppManager::createKnob<KnobString>(holder, EffectInstance::tr("Current Look").toStdString());
        knob->setName(kODTOpenDRTParamCurrentLook);
        knob->setHintToolTip(EffectInstance::tr("The look picked last in Look Preset. \"(edited)\" follows its name once a control the look "
                                                "sets holds another value.")
                                 .toStdString());
        knob->setAsLabel();
        knob->setDefaultValue(ODTOpenDRT::currentLookText(OpenDRT::LookPreset::Standard, defaults));
        knob->setEvaluateOnChange(false);
        knob->setHashExempt(true);
        page->addKnob(knob);
        currentLook = knob;
    }
    // The Standard look's tonescale is the Medium Contrast preset.
    tonescalePreset = addPresetMenu(holder,
                                    page,
                                    kODTOpenDRTParamTonescalePreset,
                                    "Tonescale Preset",
                                    "Presets specifically for the tonescale function. A number of creative options show the possibilities.  LOW CONTRAST: A low contrast tonescale curve that is intended as a starting point for further grading. Requires further contrast to be added in order to achieve something resembling a finished image, unless a very low contrast look is desired. MEDIUM CONTRAST: Slightly stronger contrast. Still quite minimal and suitable as a starting point for further grading. Still a good base to build on. HIGH CONTRAST: High contrast tonescale curve. Enough contrast to maybe be called a finished image, but also could be a good base to build on for other types of looks. ARRIBA TONESCALE: Tonescale curve used in the Arriba look preset. A relatively low-contrast tonescale with a smooth transition into shadows. Uses an approach to the toe more typical of camera style DRTs, where there is a strong positive offset, and strong shadow toe compression. SYLVAN TONESCALE: Tonescale curve used in the Sylvan look preset. Slightly higher contrast especially in shadows while still being a good starting point for further grading or look development. COLORFUL TONESCALE: Tonescale curve used in the Colorful look preset. Similar to the High Contrast tonescale curve with reduced shadow contrast. AERY TONESCALE: Tonescale curve used in the Aery look preset. A low contrast curve utilizing the Contrast Low module in a different way, pushing the width very high to act more as a highlight contrast control. UMBRA TONESCALE: A dark cinematic tonescale preset with deep low contrast shadows and strong midtone contrast. Works well with a 200 nit peak luminance. ACES 1.x: A rough match of the ACES 1.x tonescale curve. One deviation is mapping 0.0 to 0.0 through the tonescale curve, rather than mapping +0.02 to 0.0... because that is moronic. Also places the peak intersection constraint a bit higher than the original ~16 to be a bit more modern and compatible with modern camera dynamic ranges. ACES 2.0: An exact match to the ACES 2.0 tonescale function. Very low contrast in the highlights, and very strong shadow toe compression while mapping 0 to 0 through the tonescale function. Be careful with this one if adding additional shadow contrast upstream, without a strong positive offset. MARVELOUS TONESCAPE: A contrasty cinematic tonescale with strong highlight contrast. Similar to ACES 1.x but with reduced shadow contrast and softer rolloff in the highlights. Works well with higher display peak luminance. DAVINCI TONEGROAN: Another low-contrast tonescale designed as a starting point for further manipulations. Questionable choices make it not as good as other options.",
                                    choiceOptions(kTonescalePresetOptions),
                                    static_cast<int>(OpenDRT::TonescalePreset::MediumContrast));
    displayEncodingPreset = addPresetMenu(holder,
                                          page,
                                          kODTOpenDRTParamDisplayEncodingPreset,
                                          "Display Encoding Preset",
                                          "Choose the target viewing environment.",
                                          choiceOptions(kDisplayEncodingPresetOptions),
                                          static_cast<int>(OpenDRT::DisplayEncodingPreset::Rec1886));

    addSeparator(holder, page, "inputSeparator", "Input");
    KnobGroupPtr tabs[6];
    controls.assign(kControlCount, ControlKnob());
    for (int i = 0; i < kControlCount; ++i) {
        const Control& c = kControls[i];
        if ((c.section == Section::Display) && (i > 0) && (kControls[i - 1].section != Section::Display)) {
            addSeparator(holder, page, "displaySeparator", "Display");
        }
        KnobGroupPtr& tab = tabs[static_cast<int>(c.section)];
        if (!tab) {
            switch (c.section) {
            case Section::Tonescale:
                tab = addTab(holder, page, "tonescale", "Tonescale", "The tonescale curve, its contrast controls, the creative white and the surround.");
                break;
            case Section::Purity:
                tab = addTab(holder, page, "purity", "Purity", "The render space, purity compression, the purity softclip and mid purity.");
                break;
            case Section::Brilliance:
                tab = addTab(holder, page, "brillianceTab", "Brilliance", "Brilliance before and after the tonescale.");
                break;
            case Section::HueShift:
                tab = addTab(holder, page, "hueShift", "Hue Shift", "Hue contrast and the RGB and CMY hue shifts.");
                break;
            case Section::Input:
            case Section::Display:
                break;
            }
        }
        const std::string label = EffectInstance::tr(c.label).toStdString();
        const std::string hint = EffectInstance::tr(c.hint).toStdString();
        KnobIPtr created;
        switch (c.kind) {
        case ControlKind::Float: {
            KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label);
            knob->setName(c.name);
            knob->setHintToolTip(hint);
            knob->setDefaultValue((double)(defaults.*c.number));
            knob->setDisplayMinimum(c.displayMin);
            knob->setDisplayMaximum(c.displayMax);
            knob->setIncrement(c.increment);
            knob->setDecimals(c.decimals);
            controls[i].number = knob;
            created = knob;
            break;
        }
        case ControlKind::Bool: {
            KnobBoolPtr knob = AppManager::createKnob<KnobBool>(holder, label);
            knob->setName(c.name);
            knob->setHintToolTip(hint);
            knob->setDefaultValue(defaults.*c.toggle);
            knob->setAnimationEnabled(false);
            controls[i].toggle = knob;
            created = knob;
            break;
        }
        case ControlKind::Choice: {
            KnobChoicePtr knob = AppManager::createKnob<KnobChoice>(holder, label);
            knob->setName(c.name);
            knob->setHintToolTip(hint);
            knob->populateChoices(menuOptions(c.menu));
            knob->setDefaultValue(menuValue(defaults, c.menu));
            knob->setAnimationEnabled(false);
            controls[i].menu = knob;
            created = knob;
            break;
        }
        }
        if (c.sameLine) {
            created->setAddNewLine(false);
        }
        if (tab) {
            tab->addKnob(created);
        } else {
            page->addKnob(created);
        }
    }
}

OpenDRT::Settings
ODTOpenDRTOp::settings(const KnobReader& reader) const
{
    OpenDRT::Settings s;

    for (int i = 0; i < kControlCount; ++i) {
        const Control& c = kControls[i];
        switch (c.kind) {
        case ControlKind::Float:
            s.*c.number = knobValueAsFloat(reader.value(controls[i].number));
            break;
        case ControlKind::Bool:
            s.*c.toggle = reader.value(controls[i].toggle);
            break;
        case ControlKind::Choice:
            setMenuValue(s, c.menu, reader.value(controls[i].menu));
            break;
        }
    }

    return s;
}

ODTOpenDRTOp::Params
ODTOpenDRTOp::bake(const KnobReader& reader) const
{
    Params p;
    const OpenDRT::Settings s = settings(reader);
    OpenDRT::Frame frame;

    p.formatX1 = 0.;
    p.formatY1 = 0.;
    // Only the overlay reads the format, and reading it costs a metadata lookup.
    if (s.tonescaleOverlay && effect) {
        RectI format;
        const NodeMetadataConstPtr metadata = effect->getInputMetadataAt(0, reader.time(), reader.view());
        if (metadata) {
            format = metadata->getOutputFormat();
        } else if (effect->getApp() && effect->getApp()->getProject()) {
            Format projectFormat;
            effect->getApp()->getProject()->getProjectDefaultFormat(&projectFormat);
            format = projectFormat;
        }
        if ((format.width() > 0) && (format.height() > 0)) {
            frame.width = format.width();
            frame.height = format.height();
            p.formatX1 = format.x1;
            p.formatY1 = format.y1;
        }
    }
    p.baked = OpenDRT::bake(s, frame);

    return p;
}

bool
ODTOpenDRTOp::isIdentity(const Params& /*params*/,
                         const PassContext& /*context*/) const
{
    return false;
}

void
ODTOpenDRTOp::row(const Params& params,
                  const PassContext& context,
                  const RowIO& io) const
{
    const int nComps = io.nComps;
    // addAcceptedComponents() admits RGB and RGBA only; a narrower pixel has no colour to render.
    if (nComps < 3) {
        std::copy(io.src[0], io.src[0] + io.width * nComps, io.dst);

        return;
    }
    bool process[3] = { false, false, false };

    for (int c = 0; c < 3; ++c) {
        process[c] = io.channels[pixelKernelChannelBit(nComps, c)];
    }
    const double scale = context.scale.toOfxPointD().x;
    OpenDRT::Baked scaled;
    const OpenDRT::Baked* baked = &params.baked;
    if (scale != params.baked.renderScale) {
        scaled = params.baked;
        scaled.renderScale = scale;
        baked = &scaled;
    }
    const int originX = (int)std::floor(params.formatX1 * scale);
    const int y = io.y - (int)std::floor(params.formatY1 * scale);
    const float* src = io.src[0];
    float* dst = io.dst;
    for (int x = 0; x < io.width; ++x, src += nComps, dst += nComps) {
        float rgb[3] = { src[0], src[1], src[2] };
        OpenDRT::render(*baked, rgb, io.x0 + x - originX, y);
        for (int c = 0; c < 3; ++c) {
            if (process[c]) {
                dst[c] = rgb[c];
            }
        }
    }
}

GpuOpRef
ODTOpenDRTOp::gpu(const Params& params,
                  const PassContext& context) const
{
#ifdef NATRON_HAVE_GPU
    const double scale = context.scale.toOfxPointD().x;
    OpenDRT::Baked baked = params.baked;
    baked.renderScale = scale;
    ODTOpenDRTGpuParams p = {};
    p.baked = OpenDRT::packForGpu(baked);
    p.originX = (int32_t)std::floor(params.formatX1 * scale);
    p.originY = (int32_t)std::floor(params.formatY1 * scale);

    GpuOpRef ref = GpuOpRef::compiled((int)gpu::GpuKernelId::odtopendrt_wrapped, p);
    // row() passes one- and two-channel pixels through; the kernel would render them.
    ref.acceptedComponents = GpuOpRef::componentsBit(3) | GpuOpRef::componentsBit(4);

    return ref;
#else
    Q_UNUSED(params);
    Q_UNUSED(context);

    return GpuOpRef::none();
#endif
}

ODTOpenDRT::ODTOpenDRT(NodePtr node)
    : ImageNode<ODTOpenDRTOp>(node)
    , _applying(false)
{
}

ODTOpenDRT::~ODTOpenDRT()
{
}

ODTOpenDRTOp::Params
ODTOpenDRT::bakeOpenDRT(double time,
                        ViewIdx view) const
{
    return bakeParams(op(), time, view);
}

void
ODTOpenDRT::openDrtRow(const ODTOpenDRTOp::Params& params,
                       const RowIO& io) const
{
    op().row(params, PassContext(), io);
}

void
ODTOpenDRT::openDrtRow(const ODTOpenDRTOp::Params& params,
                       const PassContext& context,
                       const RowIO& io) const
{
    op().row(params, context, io);
}

OpenDRT::Settings
ODTOpenDRT::settingsAt(double time,
                       ViewIdx view) const
{
    const KnobReader reader(time, view);

    return op().settings(reader);
}

void
ODTOpenDRT::writeSettings(const OpenDRT::Settings& s)
{
    const ODTOpenDRTOp& o = op();

    for (int i = 0; i < kControlCount; ++i) {
        const Control& c = kControls[i];
        switch (c.kind) {
        case ControlKind::Float:
            if (KnobDoublePtr knob = o.controls[i].number.lock()) {
                const double v = (double)(s.*c.number);
                if (knob->getValue() != v) {
                    recordKnobEdit(knob);
                    (void)knob->setValue(v);
                }
            }
            break;
        case ControlKind::Bool:
            if (KnobBoolPtr knob = o.controls[i].toggle.lock()) {
                const bool v = s.*c.toggle;
                if (knob->getValue() != v) {
                    recordKnobEdit(knob);
                    (void)knob->setValue(v);
                }
            }
            break;
        case ControlKind::Choice:
            if (KnobChoicePtr knob = o.controls[i].menu.lock()) {
                const int v = menuValue(s, c.menu);
                if (knob->getValue() != v) {
                    recordKnobEdit(knob);
                    (void)knob->setValue(v);
                }
            }
            break;
        }
    }
}

std::string
ODTOpenDRT::currentLookText(OpenDRT::LookPreset look,
                            const OpenDRT::Settings& settings)
{
    OpenDRT::Settings reference = settings;

    OpenDRT::applyLook(reference, look);
    std::string text = OpenDRT::lookPresetLabel(look);
    if (!sameControls(reference, settings)) {
        text += " (edited)";
    }

    return text;
}

OpenDRT::LookPreset
ODTOpenDRT::pickedLook() const
{
    const KnobChoicePtr knob = op().lookPreset.lock();

    return enumAt<OpenDRT::LookPreset>(knob ? knob->getValue() : 0, OpenDRT::kLookPresetCount);
}

void
ODTOpenDRT::refreshCurrentLook(double time)
{
    const KnobStringPtr label = op().currentLook.lock();

    if (!label) {
        return;
    }
    const std::string text = currentLookText(pickedLook(), settingsAt(time, ViewIdx(0)));
    if (label->getValue() != text) {
        recordKnobEdit(label);
        (void)label->setValue(text);
    }
}

bool
ODTOpenDRT::isEdit(ValueChangedReasonEnum reason,
                   bool originatedFromMainThread) const
{
    if (!originatedFromMainThread) {
        return false;
    }
    if ((reason == eValueChangedReasonTimeChanged) || (reason == eValueChangedReasonSlaveRefresh) || (reason == eValueChangedReasonRestoreDefault)) {
        return false;
    }
    const NodePtr node = getNode();
    if (node && node->isRestoringKnobs()) {
        return false;
    }
    const AppInstancePtr app = getApp();
    if (!app) {
        return true;
    }
    // A PyPlug's script and a project load set every control after the presets; applying a
    // preset then would overwrite the values they restore.
    if (app->isCreatingPythonGroup() || (app->getProject() && app->getProject()->isLoadingProject())) {
        return false;
    }
    // An undo or redo restores the controls and the label from its own record.
    const UndoRecorderPtr recorder = app->getUndoRecorder();

    return !app->isReplayingUndo() && !(recorder && recorder->isReplaying());
}

bool
ODTOpenDRT::knobChanged(KnobI* k,
                        ValueChangedReasonEnum reason,
                        ViewSpec view,
                        double time,
                        bool originatedFromMainThread)
{
    const ODTOpenDRTOp& o = op();
    const KnobChoicePtr look = o.lookPreset.lock();
    const KnobChoicePtr tonescale = o.tonescalePreset.lock();
    const KnobChoicePtr encoding = o.displayEncodingPreset.lock();
    const KnobStringPtr label = o.currentLook.lock();

    if (label && (k == label.get())) {
        return true;
    }
    const bool isLook = look && (k == look.get());
    const bool isTonescale = tonescale && (k == tonescale.get());
    const bool isEncoding = encoding && (k == encoding.get());
    if (isLook || isTonescale || isEncoding) {
        if (!_applying && isEdit(reason, originatedFromMainThread)) {
            OpenDRT::Settings s = settingsAt(time, ViewIdx(0));
            if (isLook) {
                OpenDRT::applyLook(s, pickedLook());
            } else if (isTonescale) {
                OpenDRT::applyTonescale(s, enumAt<OpenDRT::TonescalePreset>(tonescale->getValue(), OpenDRT::kTonescalePresetCount));
            } else {
                OpenDRT::applyDisplayEncoding(s, enumAt<OpenDRT::DisplayEncodingPreset>(encoding->getValue(), OpenDRT::kDisplayEncodingPresetCount));
            }
            {
                FlagGuard applying(_applying);
                writeSettings(s);
            }
            refreshCurrentLook(time);
        }

        return true;
    }
    if (!_applying && isEdit(reason, originatedFromMainThread)) {
        const auto owns = [k](const auto& weak) {
            const auto knob = weak.lock();

            return knob && (k == knob.get());
        };
        for (const ODTOpenDRTOp::ControlKnob& control : o.controls) {
            if (owns(control.number) || owns(control.toggle) || owns(control.menu)) {
                refreshCurrentLook(time);
                break;
            }
        }
    }

    return ImageNode<ODTOpenDRTOp>::knobChanged(k, reason, view, time, originatedFromMainThread);
}

void
ODTOpenDRT::addAcceptedComponents(int inputNb,
                                  std::list<ImageLayerDesc>* comps)
{
    if (isInputMask(inputNb)) {
        StagedImageEffect::addAcceptedComponents(inputNb, comps);

        return;
    }
    comps->push_back(ImageLayerDesc::getRGBAComponents());
    comps->push_back(ImageLayerDesc::getRGBComponents());
}

NATRON_NAMESPACE_EXIT
