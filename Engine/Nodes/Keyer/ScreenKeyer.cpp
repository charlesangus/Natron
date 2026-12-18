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

#include "ScreenKeyer.h"

#include <algorithm>
#include <cfloat>
#include <cstddef>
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
#include "Engine/Nodes/Keyer/KeyerFinish.h"
#include "Engine/Nodes/Keyer/ScreenKeyerMath.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr InputSpec kScreenKeyerInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Screen", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Inside Mask", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Outside Mask", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
};

constexpr NodeSpec kScreenKeyerNodeSpec = {
    .id = PLUGINID_NATRON_SCREENKEYER,
    .label = "ScreenKeyer",
    .description = "Screen-colour keyer working in the scene-linear working space.\n"
                   "The amount of screen colour in each pixel, from its saturation on the screen's primary channel, gives "
                   "the screen matte and removes the screen colour from the foreground. Clip points, screen replace, tonal "
                   "tuning and inside and outside masks refine the key.\n"
                   "Connect a clean plate of the screen to the Screen input for an unevenly lit screen.",
    .grouping = PLUGIN_GROUP_KEYER,
    .majorVersion = PLUGIN_MAJOR_NATRON_SCREENKEYER,
    .minorVersion = 0,
    .icon = NATRON_IMAGES_PATH "NativeNodes/ScreenKeyer.png",
    .inputs = kScreenKeyerInputs,
};

constexpr ImagePipelineSpec kScreenKeyerPipeline = {
    .stages = { Stage::MaskMix, Stage::PassThroughUnprocessed },
    .layers = LayerPolicy::color(true, true, true, true),
    .op = OpKind::Custom,
};

enum ViewEnum {
    eViewSource = 0,
    eViewSourceAlpha,
    eViewScreenMatte,
    eViewInsideMask,
    eViewOutsideMask,
    eViewCombinedMatte,
    eViewStatus,
    eViewIntermediateResult,
    eViewFinalResult
};
} // anonymous namespace

struct ScreenKeyerSettings {
    bool unpremultiplyResult;
    float screenColor[3];
    float screenGain;
    float screenBalance;
    // Per-channel scales from screenKeyerBiasScale(); the despill's is the alpha bias's when they
    // are ganged.
    float alphaScale[3];
    float despillScale[3];
    bool despillUsesAlphaBias;
    float clipBlack;
    float clipWhite;
    KeyerReplaceMode screenReplace;
    // Already normalised by keyerSoftReplaceColor() for the soft mode.
    float screenReplaceColor[3];
    float midtonesAt;
    float shadowGain;
    float midtonesGain;
    float highlightsGain;
    KeyerMaskComponent insideComponent;
    KeyerSourceAlphaMode sourceAlpha;
    KeyerReplaceMode insideReplace;
    // Already normalised by keyerSoftReplaceColor() for the soft mode.
    float insideReplaceColor[3];
    KeyerMaskComponent outsideComponent;
    bool sourceHasAlpha;
    float luma[3];

    ScreenKeyerSettings()
        : unpremultiplyResult(true)
        , screenGain(1.f)
        , screenBalance(0.5f)
        , despillUsesAlphaBias(true)
        , clipBlack(0.f)
        , clipWhite(1.f)
        , screenReplace(eKeyerReplaceSoftColor)
        , midtonesAt(0.5f)
        , shadowGain(1.f)
        , midtonesGain(1.f)
        , highlightsGain(1.f)
        , insideComponent(eKeyerMaskNone)
        , sourceAlpha(eKeyerSourceAlphaIgnore)
        , insideReplace(eKeyerReplaceSoftColor)
        , outsideComponent(eKeyerMaskNone)
        , sourceHasAlpha(false)
    {
        const double* w = ColorMath::acesCgLumaWeights();
        for (int i = 0; i < 3; ++i) {
            screenColor[i] = 0.f;
            alphaScale[i] = 1.f;
            despillScale[i] = 1.f;
            screenReplaceColor[i] = 1.f;
            insideReplaceColor[i] = 1.f;
            luma[i] = (float)w[i];
        }
    }
};

namespace {
float
clampUnit(float v)
{
    return (v > 0.f) ? ((v < 1.f) ? v : 1.f) : 0.f;
}

// fg is the Source's RGBA and screen RGB; out receives RGBA. The masks are already in [0, 1].
void
keyPixel(const ScreenKeyerSettings& s,
         const float fg[4],
         const float screen[3],
         float insideMask,
         float outsideMask,
         float out[4])
{
    const float fgLuma = keyerLuma(fg[0], fg[1], fg[2], s.luma);
    const float amount = screenKeyerScreenAmountFloat(fg, screen, s.alphaScale, s.screenBalance);
    const float tonal = screenKeyerTonalGainFloat(fg, s.luma, s.midtonesAt, s.shadowGain, s.midtonesGain, s.highlightsGain);
    const float gain = s.screenGain * tonal;
    const float matte = screenKeyerMatteFloat(amount, gain);
    const float despillAmount = s.despillUsesAlphaBias ? amount : screenKeyerScreenAmountFloat(fg, screen, s.despillScale, s.screenBalance);

    float color[3];
    for (int c = 0; c < 3; ++c) {
        color[c] = screenKeyerDespillFloat(fg[c], screen[c], despillAmount);
    }

    // The despilled colour is in step with the matte held to [0, 1]: a matte below 0 comes from a
    // pixel the despill already took to nothing, so the clip raises or lowers from the held value.
    // At the default clip points the clip equals the hold, and the colour is untouched.
    const float clipped = keyerClipMatte(matte, s.clipBlack, s.clipWhite);
    const float held = clampUnit(matte);
    if (clipped > held) {
        const float diff = clipped - held;
        for (int c = 0; c < 3; ++c) {
            color[c] = color[c] + keyerReplaceAdd(s.screenReplace, fg[c], s.screenReplaceColor[c], fgLuma, diff);
        }
    } else if (clipped < held) {
        const float scale = clipped / held;
        for (int c = 0; c < 3; ++c) {
            color[c] = color[c] * scale;
        }
    }

    // The Source's alpha acts as a mask, so it is read in [0, 1] as the mask inputs are.
    const float sourceAlpha = s.sourceHasAlpha ? clampUnit(fg[3]) : 0.f;
    const float normalAlpha = s.sourceHasAlpha ? sourceAlpha : 1.f;
    const float inside = keyerInsideWithSourceAlpha(s.sourceAlpha, insideMask, sourceAlpha);
    const KeyerCombined combined = keyerCombineMasks(clipped, inside, outsideMask, s.sourceAlpha, normalAlpha);
    for (int c = 0; c < 3; ++c) {
        const float replaced = color[c] + keyerReplaceAdd(s.insideReplace, fg[c], s.insideReplaceColor[c], fgLuma, combined.insideDiff);
        out[c] = replaced * combined.colorScale;
    }
    out[3] = combined.alpha;

    if (s.unpremultiplyResult && Image::unPremultDivisorIsUsable(combined.alpha)) {
        for (int c = 0; c < 3; ++c) {
            out[c] = Image::unPremultiplyValue(out[c], combined.alpha);
        }
    }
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
// image has no pixel. An image without alpha reads alpha 0.
void
readRgbaRow(const LockedImage& locked,
            int x0,
            int y,
            int width,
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
        }
    }
}

bool
isFloatImage(const ImagePtr& image)
{
    return !image || (image->getBitDepth() == eImageBitDepthFloat);
}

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

void
placeKnob(const KnobPagePtr& page,
          const KnobGroupPtr& group,
          const KnobIPtr& knob)
{
    if (group) {
        group->addKnob(knob);
    } else {
        page->addKnob(knob);
    }
}

KnobGroupPtr
makeGroup(KnobHolder* holder,
          const KnobPagePtr& page,
          const char* name,
          const std::string& label)
{
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(holder, label);

    group->setName(name);
    group->setDefaultValue(false);
    page->addKnob(group);

    return group;
}

KnobColorPtr
makeColorKnob(KnobHolder* holder,
              const KnobPagePtr& page,
              const KnobGroupPtr& group,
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
    placeKnob(page, group, knob);

    return knob;
}

KnobDoublePtr
makeDoubleKnob(KnobHolder* holder,
               const KnobPagePtr& page,
               const KnobGroupPtr& group,
               const char* name,
               const std::string& label,
               const std::string& hint,
               double defaultValue,
               double minimum,
               double displayMinimum,
               double displayMaximum)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint);
    knob->setDefaultValue(defaultValue);
    knob->setMinimum(minimum);
    knob->setMaximum(DBL_MAX);
    knob->setDisplayMinimum(displayMinimum);
    knob->setDisplayMaximum(displayMaximum);
    knob->setIncrement(0.01);
    knob->setDecimals(4);
    placeKnob(page, group, knob);

    return knob;
}

KnobBoolPtr
makeBoolKnob(KnobHolder* holder,
             const KnobPagePtr& page,
             const KnobGroupPtr& group,
             const char* name,
             const std::string& label,
             const std::string& hint,
             bool defaultValue)
{
    KnobBoolPtr knob = AppManager::createKnob<KnobBool>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint);
    knob->setDefaultValue(defaultValue);
    placeKnob(page, group, knob);

    return knob;
}

KnobChoicePtr
makeChoiceKnob(KnobHolder* holder,
               const KnobPagePtr& page,
               const KnobGroupPtr& group,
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
    placeKnob(page, group, knob);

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

// where names what raised the matte, such as "the clip points".
std::vector<ChoiceOption>
replaceOptions(const QString& where)
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("none", "None", EffectInstance::tr("No colour is added where %1 raised the matte.").arg(where).toStdString()));
    options.push_back(ChoiceOption("source", "Source", EffectInstance::tr("The Source colour is added where %1 raised the matte.").arg(where).toStdString()));
    options.push_back(ChoiceOption("hardColor", "Hard Color", EffectInstance::tr("The replace colour is added where %1 raised the matte.").arg(where).toStdString()));
    options.push_back(ChoiceOption("softColor", "Soft Color", EffectInstance::tr("The replace colour, matched to the Source's luminance, is added where %1 raised the matte.").arg(where).toStdString()));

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

// out receives color as it is, or normalised by keyerSoftReplaceColor() for Soft Color.
void
replaceColorFor(KeyerReplaceMode mode,
                const float color[3],
                const float luma[3],
                float out[3])
{
    if (mode == eKeyerReplaceSoftColor) {
        keyerSoftReplaceColor(color, luma, out);

        return;
    }
    for (int i = 0; i < 3; ++i) {
        out[i] = color[i];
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

bool
usesReplaceColor(int mode)
{
    return (mode == (int)eKeyerReplaceHardColor) || (mode == (int)eKeyerReplaceSoftColor);
}
} // anonymous namespace

ScreenKeyer::ScreenKeyer(NodePtr node)
    : StagedImageEffect(node)
{
}

ScreenKeyer::~ScreenKeyer()
{
}

const NodeSpec*
ScreenKeyer::nodeSpec() const
{
    return staticNodeSpec<kScreenKeyerNodeSpec>();
}

const ImagePipelineSpec&
ScreenKeyer::imagePipelineSpec() const
{
    return staticImagePipelineSpec<kScreenKeyerPipeline, kScreenKeyerNodeSpec>();
}

std::string
ScreenKeyer::getInputHint(int inputNb) const
{
    switch (inputNb) {
    case kScreenKeyerInputSource:
        return tr("The foreground image to key.").toStdString();
    case kScreenKeyerInputScreen:
        return tr("The screen colour per pixel, such as a clean plate. When connected it replaces Screen Color.").toStdString();
    case kScreenKeyerInputInsideMask:
        return tr("Areas that are definitely foreground: the matte is raised to at least this mask, read through Inside Component.").toStdString();
    case kScreenKeyerInputOutsideMask:
        return tr("Areas that are definitely background: the matte is held at or below one minus this mask, read through Outside Component. It wins over the inside mask.").toStdString();
    case kScreenKeyerInputMask:
        return tr("Limits the key: outside the mask the output is the Source.").toStdString();
    }

    return EffectInstance::getInputHint(inputNb);
}

void
ScreenKeyer::addAcceptedComponents(int inputNb,
                                   std::list<ImageLayerDesc>* comps)
{
    if (isInputMask(inputNb)) {
        StagedImageEffect::addAcceptedComponents(inputNb, comps);

        return;
    }
    comps->push_back(ImageLayerDesc::getRGBAComponents());
    comps->push_back(ImageLayerDesc::getRGBComponents());
    if ((inputNb == kScreenKeyerInputInsideMask) || (inputNb == kScreenKeyerInputOutsideMask)) {
        comps->push_back(ImageLayerDesc::getAlphaComponents());
    }
}

void
ScreenKeyer::initializeKnobs()
{
    KnobPagePtr page = createControlsPage();
    const KnobGroupPtr top;

    std::vector<ChoiceOption> views;
    views.push_back(ChoiceOption("source", "Source", tr("The Source as it is.").toStdString()));
    views.push_back(ChoiceOption("sourceAlpha", "Source Alpha", tr("The Source's alpha.").toStdString()));
    views.push_back(ChoiceOption("screenMatte", "Screen Matte", tr("The matte from the screen colour, before the masks.").toStdString()));
    views.push_back(ChoiceOption("insideMask", "Inside Mask", tr("The inside mask as it is read.").toStdString()));
    views.push_back(ChoiceOption("outsideMask", "Outside Mask", tr("The outside mask as it is read.").toStdString()));
    views.push_back(ChoiceOption("combinedMatte", "Combined Matte", tr("The screen matte combined with the masks and the Source's alpha.").toStdString()));
    views.push_back(ChoiceOption("status", "Status", tr("Black where the matte is 0, white where it is 1, grey between, so that small flaws show.").toStdString()));
    views.push_back(ChoiceOption("intermediateResult", "Intermediate Result", tr("The Source with the screen matte as alpha and no despill, for keying in several passes.").toStdString()));
    views.push_back(ChoiceOption("finalResult", "Final Result", tr("The despilled foreground with the combined matte as alpha.").toStdString()));
    _view = makeChoiceKnob(this, page, top, kScreenKeyerParamView, tr("View").toStdString(),
                           tr("What the node outputs.").toStdString(), views, (int)eViewFinalResult);

    _unpremultiplyResult = makeBoolKnob(this, page, top, kScreenKeyerParamUnpremultiplyResult, tr("Unpremultiply Result").toStdString(),
                                        tr("On, the Final Result's colour is divided by its alpha, giving an unpremultiplied foreground. Off, the colour stays premultiplied by the matte.").toStdString(), true);

    const double black[3] = { 0., 0., 0. };
    _screenColor = makeColorKnob(this, page, top, kScreenKeyerParamScreenColor, tr("Screen Color").toStdString(),
                                 tr("The colour of the screen to key. Its largest channel is the screen's primary. A grey or black colour keys nothing. A connected Screen input replaces it.").toStdString(), black);
    _screenGain = makeDoubleKnob(this, page, top, kScreenKeyerParamScreenGain, tr("Screen Gain").toStdString(),
                                 tr("How much of the screen colour is removed to make the screen matte. Higher values key more.").toStdString(), 1., -DBL_MAX, 0., 2.);
    _screenBalance = makeDoubleKnob(this, page, top, kScreenKeyerParamScreenBalance, tr("Screen Balance").toStdString(),
                                    tr("How the two non-primary channels are mixed before they are compared with the primary: 1 takes the smaller, 0 the larger, 0.5 their average. Blue screens often key best near 0.95, green screens near 0.5.").toStdString(), 0.5, -DBL_MAX, 0., 1.);

    const double grey[3] = { 0.5, 0.5, 0.5 };
    _alphaBias = makeColorKnob(this, page, top, kScreenKeyerParamAlphaBias, tr("Alpha Bias").toStdString(),
                               tr("A colour treated as neutral when the matte is pulled: the Source and the screen are divided by it. Any grey changes nothing; pick a foreground colour that keys too transparent.").toStdString(), grey);
    _despillBias = makeColorKnob(this, page, top, kScreenKeyerParamDespillBias, tr("Despill Bias").toStdString(),
                                 tr("A colour treated as neutral when the screen colour is removed from the foreground. Any grey changes nothing; pick a skin or hair colour to keep its tone.").toStdString(), grey);
    _useAlphaBiasForDespill = makeBoolKnob(this, page, top, kScreenKeyerParamUseAlphaBiasForDespill, tr("Use Alpha Bias For Despill").toStdString(),
                                           tr("The despill uses Alpha Bias, and Despill Bias is ignored.").toStdString(), true);
    _screenPreblur = makeDoubleKnob(this, page, top, kScreenKeyerParamScreenPreblur, tr("Screen Preblur").toStdString(),
                                    tr("Blurs the Source, in pixels, before the matte is pulled from it, which calms grain and compression noise. The despilled colour is not blurred.").toStdString(), 0., 0., 0., 10.);

    KnobGroupPtr screenMatte = makeGroup(this, page, kScreenKeyerParamScreenMatteGroup, tr("Screen Matte").toStdString());
    _clipBlack = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamClipBlack, tr("Clip Black").toStdString(),
                                tr("Screen matte values at or below this become 0.").toStdString(), 0., -DBL_MAX, 0., 1.);
    _clipWhite = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamClipWhite, tr("Clip White").toStdString(),
                                tr("Screen matte values at or above this become 1.").toStdString(), 1., -DBL_MAX, 0., 1.);
    _clipRollback = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamClipRollback, tr("Clip Rollback").toStdString(),
                                   tr("Brings back, within this many pixels of the clipped edge, the detail the clip points removed.").toStdString(), 0., 0., 0., 10.);
    _screenDilate = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamScreenDilate, tr("Screen Dilate").toStdString(),
                                   tr("Grows the screen matte by this many pixels, or shrinks it for negative values.").toStdString(), 0., -DBL_MAX, -10., 10.);
    _screenSoftness = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamScreenSoftness, tr("Screen Softness").toStdString(),
                                     tr("Blurs the screen matte by this many pixels.").toStdString(), 0., 0., 0., 10.);
    _screenDespotBlack = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamScreenDespotBlack, tr("Screen Despot Black").toStdString(),
                                        tr("Removes isolated dark specks up to this many pixels across from the screen matte.").toStdString(), 0., 0., 0., 10.);
    _screenDespotWhite = makeDoubleKnob(this, page, screenMatte, kScreenKeyerParamScreenDespotWhite, tr("Screen Despot White").toStdString(),
                                        tr("Removes isolated light specks up to this many pixels across from the screen matte.").toStdString(), 0., 0., 0., 10.);
    _screenReplace = makeChoiceKnob(this, page, screenMatte, kScreenKeyerParamScreenReplace, tr("Screen Replace").toStdString(),
                                    tr("The colour filled in where the clip points raised the matte.").toStdString(), replaceOptions(tr("the clip points")), (int)eKeyerReplaceSoftColor);
    _screenReplaceColor = makeColorKnob(this, page, screenMatte, kScreenKeyerParamScreenReplaceColor, tr("Screen Replace Color").toStdString(),
                                        tr("The colour Hard Color and Soft Color fill in where the clip points raised the matte.").toStdString(), grey);

    KnobGroupPtr tuning = makeGroup(this, page, kScreenKeyerParamTuningGroup, tr("Tuning").toStdString());
    _midtonesAt = makeDoubleKnob(this, page, tuning, kScreenKeyerParamMidtonesAt, tr("Midtones At").toStdString(),
                                 tr("The Source luminance that counts as midtone. Shadows lie below it and highlights from twice it up.").toStdString(), 0.5, -DBL_MAX, 0., 1.);
    _shadowGain = makeDoubleKnob(this, page, tuning, kScreenKeyerParamShadowGain, tr("Shadow Gain").toStdString(),
                                 tr("Multiplies Screen Gain in the Source's shadows. Higher values key more there.").toStdString(), 1., -DBL_MAX, 0., 2.);
    _midtonesGain = makeDoubleKnob(this, page, tuning, kScreenKeyerParamMidtonesGain, tr("Midtones Gain").toStdString(),
                                   tr("Multiplies Screen Gain in the Source's midtones. Higher values key more there.").toStdString(), 1., -DBL_MAX, 0., 2.);
    _highlightsGain = makeDoubleKnob(this, page, tuning, kScreenKeyerParamHighlightsGain, tr("Highlights Gain").toStdString(),
                                     tr("Multiplies Screen Gain in the Source's highlights. Higher values key more there.").toStdString(), 1., -DBL_MAX, 0., 2.);

    KnobGroupPtr insideMask = makeGroup(this, page, kScreenKeyerParamInsideMaskGroup, tr("Inside Mask").toStdString());
    _insideComponent = makeChoiceKnob(this, page, insideMask, kScreenKeyerParamInsideComponent, tr("Inside Component").toStdString(),
                                      tr("What the Inside Mask input is read from. None ignores the input even when it is connected.").toStdString(), maskComponentOptions(), (int)eKeyerMaskNone);

    std::vector<ChoiceOption> alphas;
    alphas.push_back(ChoiceOption("ignore", "Ignore", tr("The Source's alpha is not used.").toStdString()));
    alphas.push_back(ChoiceOption("addToInsideMask", "Add To Inside Mask", tr("The Source's alpha raises the inside mask, so an earlier key's matte is kept. An RGB Source adds nothing.").toStdString()));
    alphas.push_back(ChoiceOption("normal", "Normal", tr("The matte and colour are multiplied by the Source's alpha. An RGB Source counts as alpha 1.").toStdString()));
    _sourceAlpha = makeChoiceKnob(this, page, insideMask, kScreenKeyerParamSourceAlpha, tr("Source Alpha").toStdString(),
                                  tr("How the Source's alpha, read in [0, 1], shapes the matte.").toStdString(), alphas, (int)eKeyerSourceAlphaIgnore);
    _insideReplace = makeChoiceKnob(this, page, insideMask, kScreenKeyerParamInsideReplace, tr("Inside Replace").toStdString(),
                                    tr("The colour filled in where the inside mask raised the matte.").toStdString(), replaceOptions(tr("the inside mask")), (int)eKeyerReplaceSoftColor);
    _insideReplaceColor = makeColorKnob(this, page, insideMask, kScreenKeyerParamInsideReplaceColor, tr("Inside Replace Color").toStdString(),
                                        tr("The colour Hard Color and Soft Color fill in where the inside mask raised the matte.").toStdString(), grey);

    _outsideComponent = makeChoiceKnob(this, page, top, kScreenKeyerParamOutsideComponent, tr("Outside Component").toStdString(),
                                       tr("What the Outside Mask input is read from. None ignores the input even when it is connected.").toStdString(), maskComponentOptions(), (int)eKeyerMaskNone);

    addStageKnobs(page);
    updateEnabledKnobs();
} // ScreenKeyer::initializeKnobs

void
ScreenKeyer::updateEnabledKnobs()
{
    KnobBoolPtr useAlphaBias = _useAlphaBiasForDespill.lock();
    KnobChoicePtr screenReplace = _screenReplace.lock();
    KnobChoicePtr insideComponent = _insideComponent.lock();
    KnobChoicePtr sourceAlpha = _sourceAlpha.lock();
    KnobChoicePtr insideReplace = _insideReplace.lock();

    setKnobEnabled(_despillBias.lock(), !(useAlphaBias && useAlphaBias->getValue()));
    setKnobEnabled(_screenReplaceColor.lock(), usesReplaceColor(screenReplace ? screenReplace->getValue() : (int)eKeyerReplaceSoftColor));
    const bool inside = (insideComponent && (insideComponent->getValue() != (int)eKeyerMaskNone)) || (sourceAlpha && (sourceAlpha->getValue() == (int)eKeyerSourceAlphaAddToInside));
    setKnobEnabled(insideReplace, inside);
    setKnobEnabled(_insideReplaceColor.lock(), inside && usesReplaceColor(insideReplace ? insideReplace->getValue() : (int)eKeyerReplaceSoftColor));
}

bool
ScreenKeyer::knobChanged(KnobI* k,
                         ValueChangedReasonEnum /*reason*/,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    if (!k) {
        return false;
    }
    const KnobIPtr controlling[] = { _useAlphaBiasForDespill.lock(), _screenReplace.lock(), _insideComponent.lock(), _sourceAlpha.lock(), _insideReplace.lock() };
    for (const KnobIPtr& knob : controlling) {
        if (knob && (k == knob.get())) {
            updateEnabledKnobs();

            return true;
        }
    }

    return false;
}

void
ScreenKeyer::onKnobsLoaded()
{
    updateEnabledKnobs();
}

StatusEnum
ScreenKeyer::getPreferredMetadataAt(double /*time*/,
                                    ViewIdx /*view*/,
                                    NodeMetadata& metadata)
{
    metadata.setNComps(-1, 4);

    return eStatusOK;
}

StatusEnum
ScreenKeyer::getRegionOfDefinition(U64 /*hash*/,
                                   double time,
                                   const RenderScale& scale,
                                   ViewIdx view,
                                   RectD* rod)
{
    // The union of the non-optional inputs, which is the source alone.
    EffectInstancePtr input = getInput(kScreenKeyerInputSource);

    if (!input) {
        return eStatusReplyDefault;
    }
    const RenderScale inputScale = input->supportsRenderScale() ? scale : RenderScale::identity;
    bool isProjectFormat = false;

    return (input->getRegionOfDefinition_public(input->getRenderHash(), time, inputScale, view, rod, &isProjectFormat) == eStatusFailed) ? eStatusFailed : eStatusOK;
}

bool
ScreenKeyer::isOpIdentity(double /*time*/,
                          const RenderScale& /*scale*/,
                          const RectI& /*roi*/,
                          ViewIdx /*view*/)
{
    return false;
}

bool
ScreenKeyer::resolveInputLayer(int inputNb,
                               double time,
                               ViewIdx view,
                               ImageLayerDesc* layer) const
{
    if (!getInput(inputNb)) {
        return false;
    }
    // Resolving only reads the node's selectors and its inputs' layers.
    ScreenKeyer* self = const_cast<ScreenKeyer*>(this);

    return self->resolveInputPlaneForRender(inputNb, time, view, layer, NULL);
}

bool
ScreenKeyer::sourceHasAlpha(double time,
                            ViewIdx view) const
{
    ImageLayerDesc layer;

    if (!resolveInputLayer(kScreenKeyerInputSource, time, view, &layer)) {
        return false;
    }
    const int nComps = layer.getNumComponents();

    return (nComps >= 4) || (nComps == 1);
}

void
ScreenKeyer::readSettings(double time,
                          ViewIdx view,
                          ScreenKeyerSettings* s) const
{
    s->unpremultiplyResult = readBool(_unpremultiplyResult, time, view, true);
    readColor(_screenColor, time, view, s->screenColor);
    s->screenGain = readFloat(_screenGain, time, view, 1.);
    s->screenBalance = readFloat(_screenBalance, time, view, 0.5);

    float alphaBias[3] = { 0.5f, 0.5f, 0.5f };
    float despillBias[3] = { 0.5f, 0.5f, 0.5f };
    readColor(_alphaBias, time, view, alphaBias);
    readColor(_despillBias, time, view, despillBias);
    s->despillUsesAlphaBias = readBool(_useAlphaBiasForDespill, time, view, true);
    screenKeyerBiasScale(alphaBias, s->alphaScale);
    screenKeyerBiasScale(s->despillUsesAlphaBias ? alphaBias : despillBias, s->despillScale);

    s->clipBlack = readFloat(_clipBlack, time, view, 0.);
    s->clipWhite = readFloat(_clipWhite, time, view, 1.);
    s->screenReplace = (KeyerReplaceMode)readChoice(_screenReplace, time, view, (int)eKeyerReplaceSoftColor, (int)eKeyerReplaceSoftColor);
    s->midtonesAt = readFloat(_midtonesAt, time, view, 0.5);
    s->shadowGain = readFloat(_shadowGain, time, view, 1.);
    s->midtonesGain = readFloat(_midtonesGain, time, view, 1.);
    s->highlightsGain = readFloat(_highlightsGain, time, view, 1.);
    s->insideComponent = (KeyerMaskComponent)readChoice(_insideComponent, time, view, (int)eKeyerMaskNone, (int)eKeyerMaskInvertedAlpha);
    s->sourceAlpha = (KeyerSourceAlphaMode)readChoice(_sourceAlpha, time, view, (int)eKeyerSourceAlphaIgnore, (int)eKeyerSourceAlphaNormal);
    s->insideReplace = (KeyerReplaceMode)readChoice(_insideReplace, time, view, (int)eKeyerReplaceSoftColor, (int)eKeyerReplaceSoftColor);
    s->outsideComponent = (KeyerMaskComponent)readChoice(_outsideComponent, time, view, (int)eKeyerMaskNone, (int)eKeyerMaskInvertedAlpha);
    s->sourceHasAlpha = sourceHasAlpha(time, view);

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

    float screenReplaceColor[3] = { 0.5f, 0.5f, 0.5f };
    float insideReplaceColor[3] = { 0.5f, 0.5f, 0.5f };
    readColor(_screenReplaceColor, time, view, screenReplaceColor);
    readColor(_insideReplaceColor, time, view, insideReplaceColor);
    replaceColorFor(s->screenReplace, screenReplaceColor, s->luma, s->screenReplaceColor);
    replaceColorFor(s->insideReplace, insideReplaceColor, s->luma, s->insideReplaceColor);
} // ScreenKeyer::readSettings

StatusEnum
ScreenKeyer::renderOp(const RenderActionArgs& args,
                      const StagePlan& plan)
{
    ScreenKeyerSettings settings;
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
    if (!fetch(kScreenKeyerInputScreen, &screen)) {
        return eStatusFailed;
    }
    if ((settings.insideComponent != eKeyerMaskNone) && !fetch(kScreenKeyerInputInsideMask, &inside)) {
        return eStatusFailed;
    }
    if ((settings.outsideComponent != eKeyerMaskNone) && !fetch(kScreenKeyerInputOutsideMask, &outside)) {
        return eStatusFailed;
    }
    LockedImage screenLocked;
    LockedImage insideLocked;
    LockedImage outsideLocked;
    lockImage(screen, &screenLocked);
    lockImage(inside, &insideLocked);
    lockImage(outside, &outsideLocked);
    const bool hasScreen = bool(getInput(kScreenKeyerInputScreen));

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
            readRgbaRow(screenLocked, io.x0, io.y, io.width, &screenRow[0]);
        }
        if (inside) {
            readRgbaRow(insideLocked, io.x0, io.y, io.width, &insideRow[0]);
        }
        if (outside) {
            readRgbaRow(outsideLocked, io.x0, io.y, io.width, &outsideRow[0]);
        }
        for (int i = 0; i < io.width; ++i) {
            const std::size_t p = (std::size_t)i * 4;
            const float* fg = io.src[0] + p;
            const float* screenPix = hasScreen ? &screenRow[p] : settings.screenColor;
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
} // ScreenKeyer::renderOp

bool
ScreenKeyer::canRenderOpOnGpu(const GpuQuery& /*query*/) const
{
    return false;
}

NATRON_NAMESPACE_EXIT
