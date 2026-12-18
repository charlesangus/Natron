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

#include "ColorDifferenceKeyer.h"

#include <algorithm>
#include <cfloat>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/ColorMath.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/Nodes/Keyer/ColorDifferenceMath.h"
#include "Engine/Nodes/Keyer/KeyerFinish.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/RectD.h"

#ifdef NATRON_HAVE_GPU
#include <span>

#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
constexpr InputSpec kColorDifferenceKeyerInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Screen", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Inside Mask", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Outside Mask", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
};

constexpr NodeSpec kColorDifferenceKeyerNodeSpec = {
    .id = PLUGINID_NATRON_COLORDIFFERENCEKEYER,
    .label = "ColorDifferenceKeyer",
    .description = "Colour-difference keyer working in the scene-linear working space, with no clamping.\n"
                   "The screen channel minus the weighted red and complementary channels, over the same for the screen colour, "
                   "gives the transparency. Autolevels, luminance match and luminance level refine the key, the inside and "
                   "outside masks shape it, and screen subtraction removes the screen colour from the foreground.\n"
                   "Connect a clean plate of the screen to the Screen input for an unevenly lit screen.",
    .grouping = PLUGIN_GROUP_KEYER,
    .majorVersion = PLUGIN_MAJOR_NATRON_COLORDIFFERENCEKEYER,
    .minorVersion = 0,
    .icon = NATRON_IMAGES_PATH "NativeNodes/ColorDifferenceKeyer.png",
    .inputs = kColorDifferenceKeyerInputs,
};

constexpr ImagePipelineSpec kColorDifferenceKeyerPipeline = {
    .stages = { Stage::MaskMix, Stage::PassThroughUnprocessed },
    .layers = LayerPolicy::color(true, true, true, true),
    .op = OpKind::Custom,
};

enum ScreenTypeEnum {
    eScreenTypeBlue = 0,
    eScreenTypeGreen,
    eScreenTypePick
};

#ifdef NATRON_HAVE_GPU
// Mirrors the parameter block of Kernels/colordifferencekeyer.slang, word for word.
struct ColorDifferenceKeyerGpuView {
    uint32_t offset;
    uint32_t stride;
    int32_t x1;
    int32_t y1;
    int32_t x2;
    int32_t y2;
    uint32_t comps;
};

struct ColorDifferenceKeyerGpuParams {
    uint32_t screenType;
    uint32_t flags;
    float redWeight;
    float blueGreenWeight;
    float screenRange;
    float luminanceLevel;
    float screen[3];
    float luma[3];
    float insideReplaceColor[3];
    uint32_t insideComponent;
    uint32_t outsideComponent;
    uint32_t insideReplace;
    ColorDifferenceKeyerGpuView screenView;
    ColorDifferenceKeyerGpuView insideView;
    ColorDifferenceKeyerGpuView outsideView;
};
static_assert(sizeof(ColorDifferenceKeyerGpuView) == 7 * 4, "the kernel reads a view as 7 words");
static_assert(sizeof(ColorDifferenceKeyerGpuParams) == 39 * 4, "the kernel reads 39 words");
static_assert(offsetof(ColorDifferenceKeyerGpuParams, luminanceLevel) == 5 * 4, "cdLoad() reads the luminance level at word 5");
static_assert(offsetof(ColorDifferenceKeyerGpuParams, screen) == 6 * 4, "cdLoad() reads the screen colour at word 6");
static_assert(offsetof(ColorDifferenceKeyerGpuParams, luma) == 9 * 4, "cdLoad() reads the luma weights at word 9");
static_assert(offsetof(ColorDifferenceKeyerGpuParams, insideReplaceColor) == 12 * 4, "cdLoad() reads the replace colour at word 12");
static_assert(offsetof(ColorDifferenceKeyerGpuParams, insideComponent) == 15 * 4, "cdLoad() reads the inside component at word 15");
static_assert(offsetof(ColorDifferenceKeyerGpuParams, insideReplace) == 17 * 4, "cdLoad() reads the replace mode at word 17");
static_assert(offsetof(ColorDifferenceKeyerGpuParams, screenView) == 18 * 4, "cdLoad() reads the Screen view at word 18");
static_assert(offsetof(ColorDifferenceKeyerGpuParams, insideView) == 25 * 4, "cdLoad() reads the Inside Mask view at word 25");
static_assert(offsetof(ColorDifferenceKeyerGpuParams, outsideView) == 32 * 4, "cdLoad() reads the Outside Mask view at word 32");

const uint32_t kGpuFlagLuminanceMatch = 1u;
const uint32_t kGpuFlagLuminanceLevelEnable = 2u;
const uint32_t kGpuFlagAutolevels = 4u;
const uint32_t kGpuFlagKeepYellow = 8u;
const uint32_t kGpuFlagKeepCyan = 16u;
const uint32_t kGpuFlagKeepMagenta = 32u;
const uint32_t kGpuFlagScreenSubtraction = 64u;
const uint32_t kGpuFlagHasScreen = 128u;
const uint32_t kGpuFlagHasInside = 256u;
const uint32_t kGpuFlagHasOutside = 512u;
#endif // NATRON_HAVE_GPU
} // anonymous namespace

struct ColorDifferenceKeyerSettings {
    int screenType;
    float screenColor[3];
    float redWeight;
    float blueGreenWeight;
    bool luminanceMatch;
    float screenRange;
    bool luminanceLevelEnable;
    float luminanceLevel;
    bool autolevels;
    bool keepYellow;
    bool keepCyan;
    bool keepMagenta;
    bool screenSubtraction;
    KeyerMaskComponent insideComponent;
    KeyerMaskComponent outsideComponent;
    KeyerReplaceMode insideReplace;
    // Already normalised by keyerSoftReplaceColor() for the soft mode.
    float insideReplaceColor[3];
    float luma[3];

    ColorDifferenceKeyerSettings()
        : screenType((int)eScreenTypeBlue)
        , redWeight(0.5f)
        , blueGreenWeight(0.5f)
        , luminanceMatch(false)
        , screenRange(1.f)
        , luminanceLevelEnable(false)
        , luminanceLevel(0.f)
        , autolevels(false)
        , keepYellow(false)
        , keepCyan(false)
        , keepMagenta(false)
        , screenSubtraction(true)
        , insideComponent(eKeyerMaskNone)
        , outsideComponent(eKeyerMaskNone)
        , insideReplace(eKeyerReplaceSoftColor)
    {
        screenColor[0] = screenColor[1] = 0.f;
        screenColor[2] = 1.f;
        insideReplaceColor[0] = insideReplaceColor[1] = insideReplaceColor[2] = 1.f;
        const double* w = ColorMath::acesCgLumaWeights();
        for (int i = 0; i < 3; ++i) {
            luma[i] = (float)w[i];
        }
    }
};

namespace {
// The screen colour keyed against without a Screen input.
void
fixedScreenColor(const ColorDifferenceKeyerSettings& s,
                 float out[3])
{
    out[0] = out[1] = out[2] = 0.f;
    switch (s.screenType) {
    case eScreenTypeGreen:
        out[eColorDifferenceChannelGreen] = 1.f;
        break;
    case eScreenTypePick:
        for (int c = 0; c < 3; ++c) {
            out[c] = s.screenColor[c];
        }
        break;
    case eScreenTypeBlue:
    default:
        out[eColorDifferenceChannelBlue] = 1.f;
        break;
    }
}

// fg and screen are RGB; out receives RGBA.
void
keyPixel(const ColorDifferenceKeyerSettings& s,
         const float fg[3],
         const float screen[3],
         float insideMask,
         float outsideMask,
         float out[4])
{
    int channel;
    switch (s.screenType) {
    case eScreenTypeGreen:
        channel = eColorDifferenceChannelGreen;
        break;
    case eScreenTypePick:
        channel = colorDifferencePickScreenChannel(screen);
        break;
    case eScreenTypeBlue:
    default:
        channel = eColorDifferenceChannelBlue;
        break;
    }
    float key[3] = { fg[0], fg[1], fg[2] };
    if (s.autolevels) {
        key[channel] = colorDifferenceAutolevelScreenFloat(fg, channel, s.keepYellow, s.keepCyan, s.keepMagenta);
    }
    float alpha = colorDifferenceAlphaFloat(key, screen, channel, s.redWeight, s.blueGreenWeight);
    const float fgLuma = keyerLuma(key[0], key[1], key[2], s.luma);
    const float screenLuma = keyerLuma(screen[0], screen[1], screen[2], s.luma);
    alpha = colorDifferenceLuminanceMatchFloat(alpha, fgLuma, screenLuma, s.luminanceMatch, s.screenRange);
    alpha = colorDifferenceLuminanceLevelFloat(alpha, fgLuma, screenLuma, s.luminanceLevelEnable, s.luminanceLevel);

    // The colour is premultiplied before the masks so that the inside replace adds to, and the
    // outside cap rescales, a colour already in step with the matte.
    float color[3];
    for (int c = 0; c < 3; ++c) {
        color[c] = s.screenSubtraction ? colorDifferenceScreenSubtractFloat(key[c], screen[c], alpha) : key[c] * alpha;
    }
    const KeyerCombined combined = keyerCombineMasks(alpha, insideMask, outsideMask, eKeyerSourceAlphaIgnore, 1.f);
    for (int c = 0; c < 3; ++c) {
        const float replaced = color[c] + keyerReplaceAdd(s.insideReplace, key[c], s.insideReplaceColor[c], fgLuma, combined.insideDiff);
        out[c] = replaced * combined.colorScale;
    }
    out[3] = combined.alpha;
}

// An image locked for reading by the render's calling thread. Image::getBounds() takes the
// image's lock, which a band thread must never ask for: behind a writer waiting on an image this
// render holds for reading, it blocks forever. The bounds are read once, here, instead.
struct LockedImage {
    const Image* image;
    std::shared_ptr<Image::ReadAccess> access;
    RectI bounds;

    LockedImage()
        : image(NULL)
        , access()
        , bounds()
    {
    }
};

// Fills row (r, g, b, a per pixel, width pixels from x0) from row y of the image, zero where the
// image has no pixel. An image without alpha reads alpha missingAlpha.
void
readRgbaRow(const LockedImage& locked,
            int x0,
            int y,
            int width,
            float missingAlpha,
            float* row)
{
    std::fill(row, row + (std::size_t)width * 4, 0.f);
    if (!locked.image) {
        return;
    }
    const int nComps = (int)locked.image->getComponentsCount();
    const RectI& bounds = locked.bounds;
    if ((y < bounds.y1) || (y >= bounds.y2)) {
        return;
    }
    const int start = std::max(x0, bounds.x1);
    const int end = std::min(x0 + width, bounds.x2);
    if (start >= end) {
        return;
    }
    const float* srcPix = (const float*)locked.access->pixelAt(start, y);
    float* dstPix = row + (std::size_t)(start - x0) * 4;
    for (int x = start; x < end; ++x, srcPix += nComps, dstPix += 4) {
        if (nComps >= 4) {
            dstPix[0] = srcPix[0];
            dstPix[1] = srcPix[1];
            dstPix[2] = srcPix[2];
            dstPix[3] = srcPix[3];
        } else if (nComps == 1) {
            dstPix[3] = srcPix[0];
        } else {
            dstPix[0] = srcPix[0];
            dstPix[1] = srcPix[1];
            dstPix[2] = (nComps > 2) ? srcPix[2] : 0.f;
            dstPix[3] = missingAlpha;
        }
    }
}

bool
isFloatImage(const ImagePtr& image)
{
    return !image || (image->getBitDepth() == eImageBitDepthFloat);
}

#ifdef NATRON_HAVE_GPU
// The float index of pixel (x, y) of v, false when the view does not fit the kernel's 32-bit
// indices.
bool
gpuFloatIndex(const GpuImageView& v,
              int x,
              int y,
              uint32_t* index)
{
    const uint64_t base = v.byteOffset / sizeof(float);
    const uint64_t rows = (uint64_t)std::max(0, v.bounds.height());

    if (base + rows * (uint64_t)v.rowStrideFloats > UINT32_MAX) {
        return false;
    }
    *index = (uint32_t)(base + (uint64_t)(y - v.bounds.y1) * v.rowStrideFloats + (uint64_t)(x - v.bounds.x1) * v.nComps);

    return true;
}

bool
hasGpuPixels(const GpuImageView& v)
{
    return v.buffer && !v.bounds.isNull();
}

// A view without a buffer packs as empty bounds, which the kernel reads as zero.
bool
packGpuView(const GpuImageView& v,
            ColorDifferenceKeyerGpuView* out)
{
    *out = ColorDifferenceKeyerGpuView();
    if (!hasGpuPixels(v)) {
        return true;
    }
    if (!gpuFloatIndex(v, v.bounds.x1, v.bounds.y1, &out->offset)) {
        return false;
    }
    out->stride = (uint32_t)v.rowStrideFloats;
    out->x1 = v.bounds.x1;
    out->y1 = v.bounds.y1;
    out->x2 = v.bounds.x2;
    out->y2 = v.bounds.y2;
    out->comps = (uint32_t)v.nComps;

    return true;
}
#endif // NATRON_HAVE_GPU

void
lockImage(const ImagePtr& image,
          LockedImage* locked)
{
    if (image) {
        locked->image = image.get();
        locked->bounds = image->getBounds();
        locked->access = std::make_shared<Image::ReadAccess>(image.get());
    }
}

float
clampUnit(float v)
{
    return (v > 0.f) ? ((v < 1.f) ? v : 1.f) : 0.f;
}

KnobColorPtr
makeColorKnob(KnobHolder* holder,
              const KnobPagePtr& page,
              const char* name,
              const std::string& label,
              const std::string& hint,
              const double defaults[3])
{
    KnobColorPtr knob = AppManager::createKnob<KnobColor>(holder, label, 3);

    knob->setName(name);
    knob->setHintToolTip(hint);
    for (int i = 0; i < 3; ++i) {
        knob->setDefaultValue(defaults[i], i);
        knob->setMinimum(-DBL_MAX, i);
        knob->setMaximum(DBL_MAX, i);
        knob->setDisplayMinimum(0., i);
        knob->setDisplayMaximum(1., i);
    }
    page->addKnob(knob);

    return knob;
}

KnobDoublePtr
makeDoubleKnob(KnobHolder* holder,
               const KnobPagePtr& page,
               const char* name,
               const std::string& label,
               const std::string& hint,
               double defaultValue,
               double minimum,
               double displayMaximum)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint);
    knob->setDefaultValue(defaultValue);
    knob->setMinimum(minimum);
    knob->setMaximum(DBL_MAX);
    knob->setDisplayMinimum(0.);
    knob->setDisplayMaximum(displayMaximum);
    knob->setIncrement(0.01);
    knob->setDecimals(4);
    page->addKnob(knob);

    return knob;
}

KnobBoolPtr
makeBoolKnob(KnobHolder* holder,
             const KnobPagePtr& page,
             const char* name,
             const std::string& label,
             const std::string& hint,
             bool defaultValue)
{
    KnobBoolPtr knob = AppManager::createKnob<KnobBool>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint);
    knob->setDefaultValue(defaultValue);
    page->addKnob(knob);

    return knob;
}

KnobChoicePtr
makeChoiceKnob(KnobHolder* holder,
               const KnobPagePtr& page,
               const char* name,
               const std::string& label,
               const std::string& hint,
               const std::vector<ChoiceOption>& options,
               int defaultValue)
{
    KnobChoicePtr knob = AppManager::createKnob<KnobChoice>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint);
    knob->populateChoices(options);
    knob->setDefaultValue(defaultValue);
    knob->setAnimationEnabled(false);
    page->addKnob(knob);

    return knob;
}

std::vector<ChoiceOption>
maskComponentOptions()
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("none", "None", EffectInstance::tr("The mask input is ignored, even when connected.").toStdString()));
    options.push_back(ChoiceOption("luminance", "Luminance", EffectInstance::tr("The mask is the input's luminance.").toStdString()));
    options.push_back(ChoiceOption("invertedLuminance", "Inverted Luminance", EffectInstance::tr("The mask is one minus the input's luminance.").toStdString()));
    options.push_back(ChoiceOption("alpha", "Alpha", EffectInstance::tr("The mask is the input's alpha, 0 for an input without alpha.").toStdString()));
    options.push_back(ChoiceOption("invertedAlpha", "Inverted Alpha", EffectInstance::tr("The mask is one minus the input's alpha, 1 for an input without alpha.").toStdString()));

    return options;
}

int
readChoice(const KnobChoiceWPtr& weak,
           double time,
           ViewIdx view,
           int defaultValue,
           int maxValue)
{
    KnobChoicePtr knob = weak.lock();
    const int value = knob ? knob->getValueAtTime(time, 0, view) : defaultValue;

    return ((value < 0) || (value > maxValue)) ? defaultValue : value;
}

float
readFloat(const KnobDoubleWPtr& weak,
          double time,
          ViewIdx view,
          double defaultValue)
{
    KnobDoublePtr knob = weak.lock();

    return knobValueAsFloat(knob ? knob->getValueAtTime(time, 0, view) : defaultValue);
}

bool
readBool(const KnobBoolWPtr& weak,
         double time,
         ViewIdx view,
         bool defaultValue)
{
    KnobBoolPtr knob = weak.lock();

    return knob ? knob->getValueAtTime(time, 0, view) : defaultValue;
}

void
readColor(const KnobColorWPtr& weak,
          double time,
          ViewIdx view,
          float out[3])
{
    KnobColorPtr knob = weak.lock();

    if (!knob) {
        return;
    }
    for (int i = 0; i < 3; ++i) {
        out[i] = knobValueAsFloat(knob->getValueAtTime(time, i, view));
    }
}

void
setKnobEnabled(const KnobIPtr& knob,
               bool enabled)
{
    if (knob) {
        knob->setAllDimensionsEnabled(enabled);
    }
}
} // anonymous namespace

ColorDifferenceKeyer::ColorDifferenceKeyer(NodePtr node)
    : StagedImageEffect(node)
{
}

ColorDifferenceKeyer::~ColorDifferenceKeyer()
{
}

const NodeSpec*
ColorDifferenceKeyer::nodeSpec() const
{
    return staticNodeSpec<kColorDifferenceKeyerNodeSpec>();
}

const ImagePipelineSpec&
ColorDifferenceKeyer::imagePipelineSpec() const
{
    return staticImagePipelineSpec<kColorDifferenceKeyerPipeline, kColorDifferenceKeyerNodeSpec>();
}

std::string
ColorDifferenceKeyer::getInputHint(int inputNb) const
{
    switch (inputNb) {
    case kColorDifferenceKeyerInputSource:
        return tr("The foreground image to key.").toStdString();
    case kColorDifferenceKeyerInputScreen:
        return tr("The screen colour per pixel, such as a clean plate. When connected it replaces the screen type's primary or the picked colour.").toStdString();
    case kColorDifferenceKeyerInputInsideMask:
        return tr("Areas that are definitely foreground: the matte is raised to at least this mask, read through Inside Component.").toStdString();
    case kColorDifferenceKeyerInputOutsideMask:
        return tr("Areas that are definitely background: the matte is held at or below one minus this mask, read through Outside Component. It wins over the inside mask.").toStdString();
    case kColorDifferenceKeyerInputMask:
        return tr("Limits the key: outside the mask the output is the Source.").toStdString();
    }

    return EffectInstance::getInputHint(inputNb);
}

void
ColorDifferenceKeyer::addAcceptedComponents(int inputNb,
                                            std::list<ImageLayerDesc>* comps)
{
    if (isInputMask(inputNb)) {
        StagedImageEffect::addAcceptedComponents(inputNb, comps);

        return;
    }
    comps->push_back(ImageLayerDesc::getRGBAComponents());
    comps->push_back(ImageLayerDesc::getRGBComponents());
    if ((inputNb == kColorDifferenceKeyerInputInsideMask) || (inputNb == kColorDifferenceKeyerInputOutsideMask)) {
        comps->push_back(ImageLayerDesc::getAlphaComponents());
    }
}

void
ColorDifferenceKeyer::initializeKnobs()
{
    KnobPagePtr page = createControlsPage();

    std::vector<ChoiceOption> types;
    types.push_back(ChoiceOption("blue", "Blue", tr("Key a blue screen.").toStdString()));
    types.push_back(ChoiceOption("green", "Green", tr("Key a green screen.").toStdString()));
    types.push_back(ChoiceOption("pick", "Pick", tr("Key the Screen Color: green when its green is at least its blue, else blue.").toStdString()));
    _screenType = makeChoiceKnob(this, page, kColorDifferenceKeyerParamScreenType, tr("Screen Type").toStdString(),
                                 tr("The screen being keyed. Blue and Green use the unit primary as the screen colour unless the Screen input is connected.").toStdString(), types, (int)eScreenTypeBlue);

    const double screenColor[3] = { 0., 0., 1. };
    _screenColor = makeColorKnob(this, page, kColorDifferenceKeyerParamScreenColor, tr("Screen Color").toStdString(),
                                 tr("The screen colour for the Pick screen type. A connected Screen input replaces it.").toStdString(), screenColor);

    _redWeight = makeDoubleKnob(this, page, kColorDifferenceKeyerParamRedWeight, tr("Red Weight").toStdString(),
                                tr("How much of the red channel is subtracted from the screen channel in the colour difference.").toStdString(), 0.5, -DBL_MAX, 1.);
    _blueGreenWeight = makeDoubleKnob(this, page, kColorDifferenceKeyerParamBlueGreenWeight, tr("Blue Green Weight").toStdString(),
                                      tr("How much of the complementary channel (blue for a green screen, green for a blue screen) is subtracted from the screen channel in the colour difference.").toStdString(), 0.5, -DBL_MAX, 1.);

    _luminanceMatch = makeBoolKnob(this, page, kColorDifferenceKeyerParamLuminanceMatch, tr("Luminance Match").toStdString(),
                                   tr("Keeps areas brighter than the screen opaque, such as highlights and reflections.").toStdString(), false);
    _screenRange = makeDoubleKnob(this, page, kColorDifferenceKeyerParamScreenRange, tr("Screen Range").toStdString(),
                                  tr("How bright a pixel may be, relative to the screen, and still count as screen for Luminance Match. Lower values key screen noise harder.").toStdString(), 1., 0., 2.);

    _luminanceLevel = makeDoubleKnob(this, page, kColorDifferenceKeyerParamLuminanceLevel, tr("Luminance Level").toStdString(),
                                     tr("Firms up the matte where the foreground is lighter than the screen. 0 changes nothing.").toStdString(), 0., -DBL_MAX, 1.);
    _luminanceLevelEnable = makeBoolKnob(this, page, kColorDifferenceKeyerParamLuminanceLevelEnable, tr("Luminance Level Enable").toStdString(),
                                         tr("Applies Luminance Level.").toStdString(), false);

    _autolevels = makeBoolKnob(this, page, kColorDifferenceKeyerParamAutolevels, tr("Autolevels").toStdString(),
                               tr("Limits the screen channel of saturated secondary colours that contain it, which removes hard, too transparent edges on such foreground.").toStdString(), false);
    _keepYellow = makeBoolKnob(this, page, kColorDifferenceKeyerParamKeepYellow, tr("Keep Yellow").toStdString(),
                               tr("Autolevels leaves yellow untouched.").toStdString(), false);
    _keepCyan = makeBoolKnob(this, page, kColorDifferenceKeyerParamKeepCyan, tr("Keep Cyan").toStdString(),
                             tr("Autolevels leaves cyan untouched.").toStdString(), false);
    _keepMagenta = makeBoolKnob(this, page, kColorDifferenceKeyerParamKeepMagenta, tr("Keep Magenta").toStdString(),
                                tr("Autolevels leaves magenta untouched.").toStdString(), false);

    _screenSubtraction = makeBoolKnob(this, page, kColorDifferenceKeyerParamScreenSubtraction, tr("Screen Subtraction").toStdString(),
                                      tr("Removes the screen colour from the foreground: one minus alpha times the screen is subtracted. Off, the foreground is only premultiplied by the matte.").toStdString(), true);

    _insideComponent = makeChoiceKnob(this, page, kColorDifferenceKeyerParamInsideComponent, tr("Inside Component").toStdString(),
                                      tr("What the Inside Mask input is read from. None ignores the input even when it is connected.").toStdString(), maskComponentOptions(), (int)eKeyerMaskNone);
    _outsideComponent = makeChoiceKnob(this, page, kColorDifferenceKeyerParamOutsideComponent, tr("Outside Component").toStdString(),
                                       tr("What the Outside Mask input is read from. None ignores the input even when it is connected.").toStdString(), maskComponentOptions(), (int)eKeyerMaskNone);

    std::vector<ChoiceOption> replaces;
    replaces.push_back(ChoiceOption("none", "None", tr("No colour is added where the inside mask raised the matte.").toStdString()));
    replaces.push_back(ChoiceOption("source", "Source", tr("The Source colour is added where the inside mask raised the matte.").toStdString()));
    replaces.push_back(ChoiceOption("hardColor", "Hard Color", tr("Inside Replace Color is added where the inside mask raised the matte.").toStdString()));
    replaces.push_back(ChoiceOption("softColor", "Soft Color", tr("Inside Replace Color, matched to the Source's luminance, is added where the inside mask raised the matte.").toStdString()));
    _insideReplace = makeChoiceKnob(this, page, kColorDifferenceKeyerParamInsideReplace, tr("Inside Replace").toStdString(),
                                    tr("The colour filled in where the inside mask raised the matte.").toStdString(), replaces, (int)eKeyerReplaceSoftColor);

    const double replaceColor[3] = { 0.5, 0.5, 0.5 };
    _insideReplaceColor = makeColorKnob(this, page, kColorDifferenceKeyerParamInsideReplaceColor, tr("Inside Replace Color").toStdString(),
                                        tr("The colour Hard Color and Soft Color fill in where the inside mask raised the matte.").toStdString(), replaceColor);

    addStageKnobs(page);
    updateEnabledKnobs();
}

void
ColorDifferenceKeyer::updateEnabledKnobs()
{
    KnobChoicePtr screenType = _screenType.lock();
    KnobBoolPtr luminanceMatch = _luminanceMatch.lock();
    KnobBoolPtr luminanceLevelEnable = _luminanceLevelEnable.lock();
    KnobBoolPtr autolevels = _autolevels.lock();
    KnobChoicePtr insideComponent = _insideComponent.lock();
    KnobChoicePtr insideReplace = _insideReplace.lock();

    setKnobEnabled(_screenColor.lock(), screenType && (screenType->getValue() == (int)eScreenTypePick));
    setKnobEnabled(_screenRange.lock(), luminanceMatch && luminanceMatch->getValue());
    setKnobEnabled(_luminanceLevel.lock(), luminanceLevelEnable && luminanceLevelEnable->getValue());
    const bool levels = autolevels && autolevels->getValue();
    setKnobEnabled(_keepYellow.lock(), levels);
    setKnobEnabled(_keepCyan.lock(), levels);
    setKnobEnabled(_keepMagenta.lock(), levels);
    const bool inside = insideComponent && (insideComponent->getValue() != (int)eKeyerMaskNone);
    setKnobEnabled(insideReplace, inside);
    const int replace = insideReplace ? insideReplace->getValue() : (int)eKeyerReplaceSoftColor;
    setKnobEnabled(_insideReplaceColor.lock(), inside && ((replace == (int)eKeyerReplaceHardColor) || (replace == (int)eKeyerReplaceSoftColor)));
}

bool
ColorDifferenceKeyer::knobChanged(KnobI* k,
                                  ValueChangedReasonEnum /*reason*/,
                                  ViewSpec /*view*/,
                                  double /*time*/,
                                  bool /*originatedFromMainThread*/)
{
    if (!k) {
        return false;
    }
    const KnobIPtr controlling[] = { _screenType.lock(), _luminanceMatch.lock(), _luminanceLevelEnable.lock(), _autolevels.lock(), _insideComponent.lock(), _insideReplace.lock() };
    for (const KnobIPtr& knob : controlling) {
        if (knob && (k == knob.get())) {
            updateEnabledKnobs();

            return true;
        }
    }

    return false;
}

void
ColorDifferenceKeyer::onKnobsLoaded()
{
    updateEnabledKnobs();
}

StatusEnum
ColorDifferenceKeyer::getPreferredMetadataAt(double /*time*/,
                                             ViewIdx /*view*/,
                                             NodeMetadata& metadata)
{
    metadata.setNComps(-1, 4);

    return eStatusOK;
}

StatusEnum
ColorDifferenceKeyer::getRegionOfDefinition(U64 /*hash*/,
                                            double time,
                                            const RenderScale& scale,
                                            ViewIdx view,
                                            RectD* rod)
{
    // The union of the non-optional inputs, which is the source alone.
    EffectInstancePtr input = getInput(kColorDifferenceKeyerInputSource);

    if (!input) {
        return eStatusReplyDefault;
    }
    const RenderScale inputScale = input->supportsRenderScale() ? scale : RenderScale::identity;
    bool isProjectFormat = false;

    return (input->getRegionOfDefinition_public(input->getRenderHash(), time, inputScale, view, rod, &isProjectFormat) == eStatusFailed) ? eStatusFailed : eStatusOK;
}

bool
ColorDifferenceKeyer::isOpIdentity(double /*time*/,
                                   const RenderScale& /*scale*/,
                                   const RectI& /*roi*/,
                                   ViewIdx /*view*/)
{
    return false;
}

bool
ColorDifferenceKeyer::resolveInputLayer(int inputNb,
                                        double time,
                                        ViewIdx view,
                                        ImageLayerDesc* layer) const
{
    if (!getInput(inputNb)) {
        return false;
    }
    // Resolving only reads the node's selectors and its inputs' layers.
    ColorDifferenceKeyer* self = const_cast<ColorDifferenceKeyer*>(this);

    return self->resolveInputPlaneForRender(inputNb, time, view, layer, NULL);
}

void
ColorDifferenceKeyer::readSettings(double time,
                                   ViewIdx view,
                                   ColorDifferenceKeyerSettings* s) const
{
    s->screenType = readChoice(_screenType, time, view, (int)eScreenTypeBlue, (int)eScreenTypePick);
    readColor(_screenColor, time, view, s->screenColor);
    s->redWeight = readFloat(_redWeight, time, view, 0.5);
    s->blueGreenWeight = readFloat(_blueGreenWeight, time, view, 0.5);
    s->luminanceMatch = readBool(_luminanceMatch, time, view, false);
    s->screenRange = readFloat(_screenRange, time, view, 1.);
    s->luminanceLevelEnable = readBool(_luminanceLevelEnable, time, view, false);
    s->luminanceLevel = readFloat(_luminanceLevel, time, view, 0.);
    s->autolevels = readBool(_autolevels, time, view, false);
    s->keepYellow = readBool(_keepYellow, time, view, false);
    s->keepCyan = readBool(_keepCyan, time, view, false);
    s->keepMagenta = readBool(_keepMagenta, time, view, false);
    s->screenSubtraction = readBool(_screenSubtraction, time, view, true);
    s->insideComponent = (KeyerMaskComponent)readChoice(_insideComponent, time, view, (int)eKeyerMaskNone, (int)eKeyerMaskInvertedAlpha);
    s->outsideComponent = (KeyerMaskComponent)readChoice(_outsideComponent, time, view, (int)eKeyerMaskNone, (int)eKeyerMaskInvertedAlpha);
    s->insideReplace = (KeyerReplaceMode)readChoice(_insideReplace, time, view, (int)eKeyerReplaceSoftColor, (int)eKeyerReplaceSoftColor);

    double luma[3];
    const double* fallback = ColorMath::acesCgLumaWeights();
    for (int i = 0; i < 3; ++i) {
        luma[i] = fallback[i];
    }
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    ProjectColorManagementPtr cm = project ? project->getColorManagement() : ProjectColorManagementPtr();
    if (cm) {
        cm->getWorkingLuma(luma);
    }
    for (int i = 0; i < 3; ++i) {
        s->luma[i] = (float)luma[i];
    }

    float replaceColor[3] = { 0.5f, 0.5f, 0.5f };
    readColor(_insideReplaceColor, time, view, replaceColor);
    if (s->insideReplace == eKeyerReplaceSoftColor) {
        keyerSoftReplaceColor(replaceColor, s->luma, s->insideReplaceColor);
    } else {
        for (int i = 0; i < 3; ++i) {
            s->insideReplaceColor[i] = replaceColor[i];
        }
    }
}

StatusEnum
ColorDifferenceKeyer::renderOp(const RenderActionArgs& args,
                               const StagePlan& plan)
{
    ColorDifferenceKeyerSettings settings;
    readSettings(args.time, args.view, &settings);

    // The further inputs are fetched before runStagesCpu() fetches the rest, and locked here, on
    // the calling thread; the band threads only read through them.
    const auto fetch = [&](int inputNb, ImagePtr* image) -> bool {
        ImageLayerDesc layer;
        if (resolveInputLayer(inputNb, args.time, args.view, &layer)) {
            RectI roi;
            *image = getImage(inputNb, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
        }

        return isFloatImage(*image);
    };
    ImagePtr screen;
    ImagePtr inside;
    ImagePtr outside;
    if (!fetch(kColorDifferenceKeyerInputScreen, &screen)) {
        return eStatusFailed;
    }
    if ((settings.insideComponent != eKeyerMaskNone) && !fetch(kColorDifferenceKeyerInputInsideMask, &inside)) {
        return eStatusFailed;
    }
    if ((settings.outsideComponent != eKeyerMaskNone) && !fetch(kColorDifferenceKeyerInputOutsideMask, &outside)) {
        return eStatusFailed;
    }
    LockedImage screenLocked;
    LockedImage insideLocked;
    LockedImage outsideLocked;
    lockImage(screen, &screenLocked);
    lockImage(inside, &insideLocked);
    lockImage(outside, &outsideLocked);
    const bool hasScreen = bool(getInput(kColorDifferenceKeyerInputScreen));

    float unitScreen[3];
    fixedScreenColor(settings, unitScreen);

    const auto row = [&](const RowIO& io) {
        const int nComps = io.nComps;

        // getPreferredMetadataAt() makes the output RGBA; another plane passes through.
        if (nComps != 4) {
            std::copy(io.src[0], io.src[0] + (std::size_t)io.width * nComps, io.dst);

            return;
        }
        const std::size_t n = (std::size_t)io.width * 4;
        std::vector<float> screenRow(hasScreen ? n : 0);
        std::vector<float> insideRow(inside ? n : 0);
        std::vector<float> outsideRow(outside ? n : 0);
        if (hasScreen) {
            readRgbaRow(screenLocked, io.x0, io.y, io.width, 0.f, &screenRow[0]);
        }
        if (inside) {
            readRgbaRow(insideLocked, io.x0, io.y, io.width, 0.f, &insideRow[0]);
        }
        if (outside) {
            readRgbaRow(outsideLocked, io.x0, io.y, io.width, 0.f, &outsideRow[0]);
        }
        for (int i = 0; i < io.width; ++i) {
            const std::size_t p = (std::size_t)i * 4;
            const float* fg = io.src[0] + p;
            const float* screenPix = hasScreen ? &screenRow[p] : unitScreen;
            float insideMask = 0.f;
            float outsideMask = 0.f;
            if (inside) {
                const float* m = &insideRow[p];
                insideMask = clampUnit(keyerMaskValue(settings.insideComponent, m[0], m[1], m[2], m[3], settings.luma));
            }
            if (outside) {
                const float* m = &outsideRow[p];
                outsideMask = clampUnit(keyerMaskValue(settings.outsideComponent, m[0], m[1], m[2], m[3], settings.luma));
            }
            keyPixel(settings, fg, screenPix, insideMask, outsideMask, io.dst + p);
        }
    };

    return runStagesCpu(*this, plan, args, StageRowFn(row));
} // ColorDifferenceKeyer::renderOp

bool
ColorDifferenceKeyer::canRenderOpOnGpu(const GpuQuery& query) const
{
#ifdef NATRON_HAVE_GPU
    if ((query.bitDepth != eImageBitDepthFloat) || (query.nComps != 4) || !canRunStagesGpu(resolveGpuPlan(query), query)) {
        return false;
    }
    const int further[] = { kColorDifferenceKeyerInputScreen, kColorDifferenceKeyerInputInsideMask, kColorDifferenceKeyerInputOutsideMask };
    for (int inputNb : further) {
        ImageLayerDesc layer;
        if (resolveInputLayer(inputNb, query.time, query.view, &layer) && ((layer.getNumComponents() < 1) || (layer.getNumComponents() > 4))) {
            return false;
        }
    }

    return true;
#else
    Q_UNUSED(query);

    return false;
#endif
}

bool
ColorDifferenceKeyer::getOpGpuInputLayer(int inputNb,
                                         const ImageLayerDesc& plane,
                                         double time,
                                         ViewIdx view,
                                         ImageLayerDesc* layer) const
{
    if ((inputNb != kColorDifferenceKeyerInputScreen) && (inputNb != kColorDifferenceKeyerInputInsideMask) && (inputNb != kColorDifferenceKeyerInputOutsideMask)) {
        stageGpuInputLayer(*this, inputNb, plane, time, view, layer);

        return true;
    }
    // renderOp() reads these in the layer they resolve to, whatever plane it renders.
    *layer = plane;
    ImageLayerDesc resolved;
    if (resolveInputLayer(inputNb, time, view, &resolved) && (resolved.getNumComponents() > 0)) {
        *layer = resolved;
    }

    return true;
}

StatusEnum
ColorDifferenceKeyer::renderOpGpu(const GpuRenderArgs& args)
{
#ifdef NATRON_HAVE_GPU
    const GpuQuery& query = args.query;
    if (!canRenderOpOnGpu(query)) {
        return eStatusFailed;
    }

    ColorDifferenceKeyerSettings settings;
    readSettings(query.time, query.view, &settings);

    const StagePlan plan = resolveGpuPlan(query);
    GpuRenderArgs cropped = args;
    const int sourceInput = plan.sourceInput;
    if ((sourceInput >= 0) && (sourceInput < (int)cropped.inputs.size())) {
        // Cropped to the Source's region of definition, outside which renderOp() reads zero.
        if (!stageGpuInputView(*this, args, sourceInput, &cropped.inputs[sourceInput])) {
            return eStatusFailed;
        }
    }

    // As renderOp() fetches them: the Screen whenever it resolves, a mask only when its component
    // reads it. A connected Screen without pixels is a black screen, while a mask without an image
    // reads 0 whatever its component.
    enum {
        eViewScreen = 0,
        eViewInside,
        eViewOutside,
        eViewCount
    };
    GpuImageView views[eViewCount];
    const auto stage = [&](int inputNb, GpuImageView* view) -> bool {
        ImageLayerDesc layer;

        return !resolveInputLayer(inputNb, query.time, query.view, &layer) || stageGpuInputView(*this, args, inputNb, view);
    };
    if (!stage(kColorDifferenceKeyerInputScreen, &views[eViewScreen])) {
        return eStatusFailed;
    }
    if ((settings.insideComponent != eKeyerMaskNone) && !stage(kColorDifferenceKeyerInputInsideMask, &views[eViewInside])) {
        return eStatusFailed;
    }
    if ((settings.outsideComponent != eKeyerMaskNone) && !stage(kColorDifferenceKeyerInputOutsideMask, &views[eViewOutside])) {
        return eStatusFailed;
    }

    ColorDifferenceKeyerGpuParams params = ColorDifferenceKeyerGpuParams();
    params.screenType = (uint32_t)settings.screenType;
    params.flags = (settings.luminanceMatch ? kGpuFlagLuminanceMatch : 0u) | (settings.luminanceLevelEnable ? kGpuFlagLuminanceLevelEnable : 0u) | (settings.autolevels ? kGpuFlagAutolevels : 0u)
        | (settings.keepYellow ? kGpuFlagKeepYellow : 0u) | (settings.keepCyan ? kGpuFlagKeepCyan : 0u) | (settings.keepMagenta ? kGpuFlagKeepMagenta : 0u)
        | (settings.screenSubtraction ? kGpuFlagScreenSubtraction : 0u) | (getInput(kColorDifferenceKeyerInputScreen) ? kGpuFlagHasScreen : 0u)
        | (hasGpuPixels(views[eViewInside]) ? kGpuFlagHasInside : 0u) | (hasGpuPixels(views[eViewOutside]) ? kGpuFlagHasOutside : 0u);
    params.redWeight = settings.redWeight;
    params.blueGreenWeight = settings.blueGreenWeight;
    params.screenRange = settings.screenRange;
    params.luminanceLevel = settings.luminanceLevel;
    fixedScreenColor(settings, params.screen);
    for (int c = 0; c < 3; ++c) {
        params.luma[c] = settings.luma[c];
        params.insideReplaceColor[c] = settings.insideReplaceColor[c];
    }
    params.insideComponent = (uint32_t)settings.insideComponent;
    params.outsideComponent = (uint32_t)settings.outsideComponent;
    params.insideReplace = (uint32_t)settings.insideReplace;
    if (!packGpuView(views[eViewScreen], &params.screenView) || !packGpuView(views[eViewInside], &params.insideView) || !packGpuView(views[eViewOutside], &params.outsideView)) {
        return eStatusFailed;
    }

    PixelKernelGpu op;
    op.kernel = (int)gpu::GpuKernelId::colordifferencekeyer_wrapped;
    op.setParams(params);

    return recordStagesGpuKernelInputs(plan, cropped, op, std::span<const GpuImageView>(views, eViewCount));
#else
    Q_UNUSED(args);

    return eStatusFailed;
#endif
} // ColorDifferenceKeyer::renderOpGpu

NATRON_NAMESPACE_EXIT
