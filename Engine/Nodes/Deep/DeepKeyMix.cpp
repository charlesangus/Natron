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

#include "DeepKeyMix.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepLayers.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

namespace {
bool
isDepthChannelName(const std::string& name)
{
    return (name == "Z") || (name == "ZBack");
}

// One input's buffers resolved against the output's channel list once per render, so that the
// per-pixel passes only ever index.
struct KeyMixInput {
    DeepImagePtr image;
    const float* z = nullptr;
    const float* zback = nullptr;
    std::vector<const float*> channels;

    void init(const DeepImagePtr& source,
              const std::vector<std::string>& channelNames)
    {
        image = source;
        channels.assign(channelNames.size(), nullptr);
        if (!image) {
            return;
        }
        const DeepChannelBuffer* zBuffer = image->getChannel("Z");
        const DeepChannelBuffer* zBackBuffer = image->getChannel("ZBack");
        z = zBuffer ? zBuffer->data() : nullptr;
        zback = zBackBuffer ? zBackBuffer->data() : nullptr;
        for (std::size_t c = 0; c < channelNames.size(); ++c) {
            const DeepChannelBuffer* buffer = image->getChannel(channelNames[c]);
            channels[c] = buffer ? buffer->data() : nullptr;
        }
    }

    // The sample table index of the pixel at (x, y), or -1 when this input has nothing there.
    std::ptrdiff_t pixelIndex(int x,
                              int y) const
    {
        if (!image || !z) {
            return -1;
        }
        const RectI& bounds = image->getBounds();
        if (!bounds.contains(x, y)) {
            return -1;
        }

        return ((std::ptrdiff_t)(y - bounds.y1) * (std::ptrdiff_t)bounds.width()) + (std::ptrdiff_t)(x - bounds.x1);
    }

    U32 sampleCount(std::ptrdiff_t index) const
    {
        return (index < 0) ? 0 : image->getSampleTable().getCount((std::size_t)index);
    }

    // Appends this input's samples at index to out from slot *next. A selected channel is
    // scaled by selectedScale, an unselected one by otherScale; a channel this input lacks is 0.
    void append(std::ptrdiff_t index,
                const std::vector<char>& selected,
                float selectedScale,
                float otherScale,
                const MutableDeepPixelView& out,
                int* next) const
    {
        const U32 count = sampleCount(index);

        if (count == 0) {
            return;
        }
        const U64 offset = image->getSampleTable().getOffset((std::size_t)index);
        for (U32 s = 0; s < count; ++s) {
            const int slot = *next + (int)s;
            out.z[slot] = z[offset + s];
            out.zback[slot] = zback ? zback[offset + s] : out.z[slot];
            for (int c = 0; c < out.numChannels; ++c) {
                const float scale = selected[c] ? selectedScale : otherScale;
                out.channels[c][slot] = channels[c] ? (channels[c][offset + s] * scale) : 0.f;
            }
        }
        *next += (int)count;
    }
};

bool
getInputRoD(EffectInstance& effect,
            int inputNb,
            double time,
            const RenderScale& scale,
            ViewIdx view,
            RectD* rod)
{
    EffectInstancePtr input = effect.getInput(inputNb);

    if (!input) {
        return false;
    }
    bool isProjectFormat = false;

    return input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, rod, &isProjectFormat) != eStatusFailed;
}
} // anonymous namespace

DeepKeyMix::DeepKeyMix(NodePtr node)
    : NativeEffectBase(node)
    , _channels()
    , _maskInvert()
    , _mix()
    , _setBBox()
{
}

DeepKeyMix::~DeepKeyMix()
{
}

const NodeSpec*
DeepKeyMix::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
DeepKeyMix::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobChannelSetPtr channels = createKnob<KnobChannelSet>(tr("Channels"));
    channels->setName(kDeepKeyMixParamChannels);
    channels->setAnimationEnabled(false);
    channels->setIsMetadataSlave(true);
    {
        std::vector<ChannelSetRow> all(1);
        all[0].mode = ChannelSetRow::eModeAll;
        channels->setDefaultValue(channels->encodeRows(all));
    }
    channels->setHintToolTip(tr("The channels A is mixed into. Leaving a channel out keeps B's value of it on B's "
                                "samples and zeroes it on A's, and keeps B's samples wherever A is mixed in."));
    page->addKnob(channels);
    _channels = channels;

    KnobBoolPtr maskInvert = createKnob<KnobBool>(tr("Invert Mask"));
    maskInvert->setName(kDeepKeyMixParamMaskInvert);
    maskInvert->setHintToolTip(tr("When checked, A is used where the mask is 0 and B where it is 1."));
    maskInvert->setDefaultValue(false);
    page->addKnob(maskInvert);
    _maskInvert = maskInvert;

    KnobDoublePtr mix = createKnob<KnobDouble>(tr("Mix"));
    mix->setName(kDeepKeyMixParamMix);
    mix->setHintToolTip(tr("Dissolves between B alone at 0 and the full key mix at 1."));
    mix->setDefaultValue(1.);
    mix->setIncrement(0.01);
    mix->setMinimum(0.);
    mix->setMaximum(1.);
    mix->setDisplayMinimum(0.);
    mix->setDisplayMaximum(1.);
    page->addKnob(mix);
    _mix = mix;

    KnobChoicePtr setBBox = createKnob<KnobChoice>(tr("Set BBox"));
    setBBox->setName(kDeepKeyMixParamSetBBox);
    setBBox->setHintToolTip(tr("The output's region of definition."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("union", tr("union").toStdString(), tr("The union of A and B.").toStdString()));
        options.push_back(ChoiceOption("B", "B", tr("Input B's.").toStdString()));
        options.push_back(ChoiceOption("A", "A", tr("Input A's.").toStdString()));
        setBBox->populateChoices(options);
    }
    setBBox->setDefaultValue((int)eBBoxUnion);
    page->addKnob(setBBox);
    _setBBox = setBBox;

    NodePtr node = getNode();
    if (node) {
        node->declareLayerKnob(channels, kDeepKeyMixInputB, LayerKnobSpec::eRoleInputBound);
    }
} // DeepKeyMix::initializeKnobs

void
DeepKeyMix::getDeepLayers(double time,
                          ViewIdx view,
                          std::list<ImageLayerDesc>* layers)
{
    std::list<ImageLayerDesc> fromB;
    std::list<ImageLayerDesc> fromA;
    getPresentLayers(time, view, kDeepKeyMixInputB, &fromB);
    getPresentLayers(time, view, kDeepKeyMixInputA, &fromA);
    if (fromA.empty() && fromB.empty()) {
        return;
    }
    // Going through channel names makes the colour storage the narrowest one covering both
    // inputs' colour, which is the render's channel union.
    std::vector<std::string> names;
    std::set<std::string> seen;
    for (int input = 0; input < 2; ++input) {
        const std::list<ImageLayerDesc>& inputLayers = (input == 0) ? fromB : fromA;
        for (std::list<ImageLayerDesc>::const_iterator it = inputLayers.begin(); it != inputLayers.end(); ++it) {
            for (int c = 0; c < it->getNumComponents(); ++c) {
                const std::string name = DeepLayers::channelName(*it, c);
                if (!name.empty() && seen.insert(name).second) {
                    names.push_back(name);
                }
            }
        }
    }
    DeepLayers::groupDeepChannels(names, layers);
}

std::set<std::string>
DeepKeyMix::selectedChannels(double time,
                             ViewIdx view)
{
    std::set<std::string> names;
    KnobChannelSetPtr channels = _channels.lock();

    if (!channels) {
        return names;
    }
    std::list<ImageLayerDesc> present;
    getDeepLayers(time, view, &present);
    const std::vector<ResolvedLayer> resolved = channels->resolve(present);
    for (std::vector<ResolvedLayer>::const_iterator it = resolved.begin(); it != resolved.end(); ++it) {
        for (int c = 0; c < it->desc.getNumComponents(); ++c) {
            if (it->isChannelSelected(c)) {
                names.insert(DeepLayers::channelName(it->desc, c));
            }
        }
    }

    return names;
}

bool
DeepKeyMix::isMaskOpen(double time,
                       ViewIdx view)
{
    if (!getInput(kDeepKeyMixInputMask) || !isMaskEnabled(kDeepKeyMixInputMask)) {
        return true;
    }
    std::list<ImageLayerDesc> available;
    getAvailableLayers(time, view, kDeepKeyMixInputMask, &available);
    ImageLayerDesc layer;

    return getMaskChannel(kDeepKeyMixInputMask, available, &layer) < 0;
}

StatusEnum
DeepKeyMix::getRegionOfDefinition(U64 /*hash*/,
                                  double time,
                                  const RenderScale& scale,
                                  ViewIdx view,
                                  RectD* rod)
{
    const Route answer = route(time, view);
    bool found = false;

    if (answer.kind != Route::Kind::None) {
        found = getInputRoD(*this, kDeepKeyMixInputB, time, scale, view, rod);
    } else {
        KnobChoicePtr setBBox = _setBBox.lock();
        const int bbox = setBBox ? setBBox->getValueAtTime(time, 0, view) : (int)eBBoxUnion;
        const bool hasB = getInput(kDeepKeyMixInputB) != nullptr;
        RectD inputRoD;
        if ((bbox != eBBoxA) || !getInput(kDeepKeyMixInputA)) {
            found = getInputRoD(*this, kDeepKeyMixInputB, time, scale, view, rod);
        }
        if (((bbox != eBBoxB) || !hasB) && getInputRoD(*this, kDeepKeyMixInputA, time, scale, view, &inputRoD)) {
            if (!found || rod->isNull()) {
                *rod = inputRoD;
            } else if (!inputRoD.isNull()) {
                rod->merge(inputRoD);
            }
            found = true;
        }
    }

    return found ? eStatusOK : eStatusReplyDefault;
}

Route
DeepKeyMix::route(double time,
                  ViewIdx view)
{
    if (!getInput(kDeepKeyMixInputB)) {
        return Route::none();
    }
    KnobDoublePtr mix = _mix.lock();
    const double mixValue = mix ? mix->getValueAtTime(time, 0, view) : 1.;
    if (!getInput(kDeepKeyMixInputA) || (mixValue <= 0.) || selectedChannels(time, view).empty() || isMaskOpen(time, view)) {
        clearPersistentMessage(false);

        return Route::input(kDeepKeyMixInputB, time);
    }

    return Route::none();
}

ImagePtr
DeepKeyMix::renderMask(const DeepRenderActionArgs& args,
                       const RectI& bounds,
                       int* channelIndex,
                       bool* failed)
{
    *channelIndex = -1;
    EffectInstancePtr mask = getInput(kDeepKeyMixInputMask);
    if (!mask) {
        return ImagePtr();
    }
    std::list<ImageLayerDesc> available;
    getAvailableLayers(args.time, args.view, kDeepKeyMixInputMask, &available);
    ImageLayerDesc layer;
    const int channel = getMaskChannel(kDeepKeyMixInputMask, available, &layer);
    if ((channel < 0) || (layer.getNumComponents() == 0)) {
        return ImagePtr();
    }

    std::list<ImageLayerDesc> components;
    components.push_back(layer);
    RenderRoIArgs roiArgs(args.time,
                          args.scale,
                          args.mipmapLevel,
                          args.view,
                          args.byPassCache,
                          bounds,
                          RectD(),
                          components,
                          eImageBitDepthFloat,
                          false /*calledFromGetImage*/,
                          this,
                          eStorageModeRAM,
                          args.time);
    std::map<ImageLayerDesc, ImagePtr> planes;
    if (mask->renderRoI(roiArgs, &planes) != eRenderRoIRetCodeOk) {
        *failed = true;

        return ImagePtr();
    }
    std::map<ImageLayerDesc, ImagePtr>::const_iterator found = planes.find(layer);
    if (found == planes.end()) {
        found = planes.begin();
    }
    if ((found == planes.end()) || !found->second || (found->second->getBitDepth() != eImageBitDepthFloat) || (channel >= (int)found->second->getComponentsCount())) {
        return ImagePtr();
    }
    *channelIndex = channel;

    return found->second;
}

StatusEnum
DeepKeyMix::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr b = getInput(kDeepKeyMixInputB) ? args.getInputDeepImage(kDeepKeyMixInputB) : DeepImagePtr();
    const DeepImagePtr a = getInput(kDeepKeyMixInputA) ? args.getInputDeepImage(kDeepKeyMixInputA) : DeepImagePtr();

    if (!a && !b) {
        setPersistentMessage(eMessageTypeError, tr("Nothing to mix: neither B nor A carries deep data.").toStdString());

        return eStatusFailed;
    }

    std::set<std::string> names;
    for (int input = 0; input < 2; ++input) {
        const DeepImagePtr& image = (input == 0) ? b : a;
        if (!image) {
            continue;
        }
        for (std::map<std::string, DeepChannelBuffer>::const_iterator it = image->getChannels().begin(); it != image->getChannels().end(); ++it) {
            if (!isDepthChannelName(it->first)) {
                names.insert(it->first);
            }
        }
    }
    const std::vector<std::string> channelNames(names.begin(), names.end());
    if (channelNames.empty()) {
        setPersistentMessage(eMessageTypeError, tr("Nothing to mix: the deep data has no channels besides Z and ZBack.").toStdString());

        return eStatusFailed;
    }
    // Nothing this node does reads the alpha index, so inputs without alpha still report a
    // well-formed one.
    int alphaChannelIndex = 0;
    for (std::size_t c = 0; c < channelNames.size(); ++c) {
        if (channelNames[c] == "A") {
            alphaChannelIndex = (int)c;
            break;
        }
    }

    const std::set<std::string> selectedNames = selectedChannels(args.time, args.view);
    std::vector<char> selected(channelNames.size(), 0);
    bool allSelected = true;
    for (std::size_t c = 0; c < channelNames.size(); ++c) {
        selected[c] = (selectedNames.find(channelNames[c]) != selectedNames.end()) ? 1 : 0;
        allSelected = allSelected && selected[c];
    }

    KnobDoublePtr mixKnob = _mix.lock();
    const float mix = mixKnob ? (float)mixKnob->getValueAtTime(args.time, 0, args.view) : 1.f;
    KnobBoolPtr maskInvertKnob = _maskInvert.lock();
    const bool invert = maskInvertKnob && maskInvertKnob->getValueAtTime(args.time, 0, args.view);

    const RectI bounds = args.outputDeepImage ? args.outputDeepImage->getBounds() : args.roi;
    const bool maskOpen = isMaskOpen(args.time, args.view);
    int maskChannel = -1;
    ImagePtr maskImage;
    if (!maskOpen) {
        bool failed = false;
        maskImage = renderMask(args, bounds, &maskChannel, &failed);
        if (failed) {
            return eStatusFailed;
        }
    }
    std::shared_ptr<Image::ReadAccess> maskAccess;
    RectI maskBounds;
    int maskComps = 0;
    if (maskImage) {
        maskAccess = std::make_shared<Image::ReadAccess>(maskImage.get());
        maskBounds = maskImage->getBounds();
        maskComps = (int)maskImage->getComponentsCount();
    }

    // An open mask applies no key mix, as the 2D KeyMix does: B passes through and Invert Mask
    // has nothing to invert.
    const auto mixingAt = [&maskAccess, &maskBounds, maskOpen, maskChannel, maskComps, invert, mix](int x, int y) -> float {
        if (maskOpen) {
            return 0.f;
        }
        float value = 0.f;
        if (maskAccess && (maskChannel < maskComps) && maskBounds.contains(x, y)) {
            const float* pixel = (const float*)maskAccess->pixelAt(x, y);
            value = pixel ? std::min(1.f, std::max(0.f, pixel[maskChannel])) : 0.f;
        }
        if (invert) {
            value = 1.f - value;
        }

        return value * mix;
    };

    KeyMixInput inputB;
    KeyMixInput inputA;
    inputB.init(b, channelNames);
    inputA.init(a, channelNames);
    clearPersistentMessage(false);

    return renderDeepTwoPass(args, channelNames, alphaChannelIndex, [&inputA, &inputB, &mixingAt, allSelected](int x, int y) -> U32 {
        const float m = mixingAt(x, y);
        const U32 countB = inputB.sampleCount(inputB.pixelIndex(x, y));
        if (m <= 0.f) {
            return countB;
        }
        const U32 countA = inputA.sampleCount(inputA.pixelIndex(x, y));
        if ((m >= 1.f) && allSelected) {
            return countA;
        }

        return countB + countA; }, [&inputA, &inputB, &mixingAt, &selected, allSelected](int x, int y, const MutableDeepPixelView& out) {
        const float m = mixingAt(x, y);
        int next = 0;
        if (m <= 0.f) {
            inputB.append(inputB.pixelIndex(x, y), selected, 1.f, 1.f, out, &next);

            return;
        }
        if ((m >= 1.f) && allSelected) {
            inputA.append(inputA.pixelIndex(x, y), selected, 1.f, 1.f, out, &next);

            return;
        }
        const float clamped = std::min(1.f, m);
        inputB.append(inputB.pixelIndex(x, y), selected, 1.f - clamped, 1.f, out, &next);
        inputA.append(inputA.pixelIndex(x, y), selected, clamped, 0.f, out, &next); }, false);
} // DeepKeyMix::renderDeep

NATRON_NAMESPACE_EXIT
