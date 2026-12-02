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

#include "DeepMerge.h"

#include <algorithm>
#include <bitset>
#include <cstddef>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/DeepFlatten.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepLayers.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

namespace {
bool
isDepthChannelName(const std::string& name)
{
    return (name == "Z") || (name == "ZBack");
}

bool
hasSamples(const DeepImagePtr& image)
{
    return image && (image->getSampleTable().getTotalSampleCount() > 0);
}

// One input's buffers resolved against the output's channel list once per render, so that the
// per-pixel passes only ever index.
struct DeepInputView {
    DeepImagePtr image;
    const float* z;
    const float* zback;
    std::vector<const float*> channels;

    DeepInputView()
        : image()
        , z(nullptr)
        , zback(nullptr)
        , channels()
    {
    }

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

    // The index into the sample table of the pixel at (x, y), or -1 when this input has nothing
    // there: no image, no depths at all, or (x, y) outside its bounds.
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

    U64 sampleOffset(std::ptrdiff_t index) const
    {
        return image->getSampleTable().getOffset((std::size_t)index);
    }
};

void
copySample(const DeepPixelView& src,
           int srcIndex,
           const MutableDeepPixelView& dst,
           int dstIndex)
{
    dst.z[dstIndex] = src.z[srcIndex];
    dst.zback[dstIndex] = src.zbackAt(srcIndex);
    for (int c = 0; c < src.numChannels; ++c) {
        dst.channels[c][dstIndex] = src.channels[c][srcIndex];
    }
}

// Writes input's samples at pixel index into out starting at slot *next, advancing *next past
// them. A channel the input lacks is zero on its samples.
void
appendSamples(const DeepInputView& input,
              std::ptrdiff_t index,
              const MutableDeepPixelView& out,
              int* next)
{
    const U32 count = input.sampleCount(index);

    if (count == 0) {
        return;
    }
    const U64 offset = input.sampleOffset(index);
    for (U32 s = 0; s < count; ++s) {
        const int slot = *next + (int)s;
        out.z[slot] = input.z[offset + s];
        out.zback[slot] = input.zback ? input.zback[offset + s] : out.z[slot];
        for (int c = 0; c < out.numChannels; ++c) {
            out.channels[c][slot] = input.channels[c] ? input.channels[c][offset + s] : 0.f;
        }
    }
    *next += (int)count;
}

struct CombineWorkspace {
    std::vector<int> order;
    DeepPixelScratch copy;
};

CombineWorkspace&
combineWorkspace()
{
    static thread_local CombineWorkspace workspace;

    return workspace;
}

void
sortSamplesInPlace(const MutableDeepPixelView& out)
{
    CombineWorkspace& ws = combineWorkspace();

    DeepPixelOps::sortSamplesByDepth(out, ws.order);

    bool alreadySorted = true;
    for (int s = 0; s < out.numSamples; ++s) {
        if (ws.order[s] != s) {
            alreadySorted = false;
            break;
        }
    }
    if (alreadySorted) {
        return;
    }

    ws.copy.reset(out.numChannels, out.alphaChannelIndex);
    ws.copy.setSampleCount(out.numSamples);
    const MutableDeepPixelView copy = ws.copy.view();
    for (int s = 0; s < out.numSamples; ++s) {
        copySample(out, s, copy, s);
    }
    for (int s = 0; s < out.numSamples; ++s) {
        copySample(copy, ws.order[s], out, s);
    }
}

struct HoldoutWorkspace {
    DeepHoldoutMatte holdout;
    std::vector<const float*> aChannels;
};

HoldoutWorkspace&
holdoutWorkspace()
{
    static thread_local HoldoutWorkspace workspace;

    return workspace;
}
} // anonymous namespace

const NodeSpec*
DeepMerge::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
DeepMerge::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));
    KnobChoicePtr operation = createKnob<KnobChoice>(tr("Operation"));

    operation->setName("operation");
    operation->setAnimationEnabled(false);
    {
        std::vector<ChoiceOption> choices;
        choices.push_back(ChoiceOption("combine", "Combine", tr("Both inputs' samples, sorted by depth into one pixel.").toStdString()));
        choices.push_back(ChoiceOption("holdout", "Holdout", tr("A's samples, attenuated by whatever of B lies in front of them.").toStdString()));
        operation->populateChoices(choices);
    }
    operation->setDefaultValue((int)eOperationCombine);
    operation->setIsMetadataSlave(true);
    page->addKnob(operation);
    _operation = operation;

    KnobChoicePtr holdoutOutput = createKnob<KnobChoice>(tr("Holdout Output"));
    holdoutOutput->setName("holdoutOutput");
    holdoutOutput->setHintToolTip(tr("What Holdout hands on. Deep: the held-out samples. Flattened: those samples "
                                     "composited front-to-back into a flat image, every layer of A included. Matte: "
                                     "the alpha of that flat image alone.")
                                      .toStdString());
    holdoutOutput->setAnimationEnabled(false);
    {
        std::vector<ChoiceOption> choices;
        choices.push_back(ChoiceOption("deep", "Deep", tr("The held-out samples, as deep data.").toStdString()));
        choices.push_back(ChoiceOption("flattened", "Flattened", tr("The held-out samples flattened into a flat image.").toStdString()));
        choices.push_back(ChoiceOption("matte", "Matte", tr("The alpha of the flattened held-out samples, as a flat alpha image.").toStdString()));
        holdoutOutput->populateChoices(choices);
    }
    holdoutOutput->setDefaultValue((int)eHoldoutOutputDeep);
    holdoutOutput->setIsMetadataSlave(true);
    holdoutOutput->setSecret(true);
    page->addKnob(holdoutOutput);
    _holdoutOutput = holdoutOutput;
}

DeepMerge::OperationEnum
DeepMerge::getOperation() const
{
    KnobChoicePtr operation = _operation.lock();

    return (operation && (operation->getValue() == (int)eOperationHoldout)) ? eOperationHoldout : eOperationCombine;
}

DeepMerge::HoldoutOutputEnum
DeepMerge::getHoldoutOutput() const
{
    if (getOperation() != eOperationHoldout) {
        return eHoldoutOutputDeep;
    }

    KnobChoicePtr holdoutOutput = _holdoutOutput.lock();
    const int value = holdoutOutput ? holdoutOutput->getValue() : (int)eHoldoutOutputDeep;
    if (value == (int)eHoldoutOutputFlattened) {
        return eHoldoutOutputFlattened;
    }
    if (value == (int)eHoldoutOutputMatte) {
        return eHoldoutOutputMatte;
    }

    return eHoldoutOutputDeep;
}

DataKindEnum
DeepMerge::getOutputDataKind() const
{
    return outputsFlatImage() ? eDataKindImage : eDataKindDeep;
}

bool
DeepMerge::isMultiPlanar() const
{
    return outputsFlatImage();
}

bool
DeepMerge::producesMetadataLayerImplicitly() const
{
    return !outputsFlatImage();
}

EffectInstance::PassThroughEnum
DeepMerge::isPassThroughForNonRenderedLayers() const
{
    // The inputs are deep: their layers are not flat images this node could hand on unrendered.
    return outputsFlatImage() ? EffectInstance::ePassThroughBlockNonRenderedLayers : NativeEffectBase::isPassThroughForNonRenderedLayers();
}

void
DeepMerge::addAcceptedComponents(int inputNb,
                                 std::list<ImageLayerDesc>* comps)
{
    NativeEffectBase::addAcceptedComponents(inputNb, comps);
    comps->push_back(ImageLayerDesc::getXYComponents());
}

void
DeepMerge::addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const
{
    depths->push_back(eImageBitDepthFloat);
}

// The image render path pre-renders every input it is told frames are needed from through
// renderRoI(), which on a deep input yields nothing and would sit in the image cache under that
// input's hash. The flat outputs pull their deep inputs through renderDeepRoI() from render()
// instead, so the image path is told nothing; the deep output fetches its inputs by these.
FramesNeededMap
DeepMerge::getFramesNeeded(double time,
                           ViewIdx view)
{
    if (outputsFlatImage()) {
        return FramesNeededMap();
    }

    return NativeEffectBase::getFramesNeeded(time, view);
}

void
DeepMerge::getRegionsOfInterest(double time,
                                const RenderScale& scale,
                                const RectD& outputRoD,
                                const RectD& renderWindow,
                                ViewIdx view,
                                RoIMap* ret)
{
    if (outputsFlatImage()) {
        return;
    }
    NativeEffectBase::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);
}

void
DeepMerge::refreshHoldoutOutputState()
{
    KnobChoicePtr holdoutOutput = _holdoutOutput.lock();

    if (holdoutOutput) {
        holdoutOutput->setSecret(getOperation() != eOperationHoldout);
    }

    // Invalidating re-checks every connection reachable from this node and repaints its edges, so
    // it is only worth doing when the kind actually flipped.
    const bool flat = outputsFlatImage();
    if (flat == _outputsFlatImageKnown) {
        return;
    }
    _outputsFlatImageKnown = flat;
    NodePtr node = getNode();
    if (node) {
        node->invalidateEffectiveOutputDataKindCache();
    }
}

bool
DeepMerge::knobChanged(KnobI* k,
                       ValueChangedReasonEnum /*reason*/,
                       ViewSpec /*view*/,
                       double /*time*/,
                       bool /*originatedFromMainThread*/)
{
    KnobChoicePtr operation = _operation.lock();
    KnobChoicePtr holdoutOutput = _holdoutOutput.lock();

    if ((operation && (k == operation.get())) || (holdoutOutput && (k == holdoutOutput.get()))) {
        refreshHoldoutOutputState();

        return true;
    }

    return false;
}

void
DeepMerge::onKnobsLoaded()
{
    refreshHoldoutOutputState();
}

void
DeepMerge::getComponentsNeededAndProduced(double time,
                                          ViewIdx view,
                                          EffectInstance::ComponentsNeededMap* comps,
                                          double* passThroughTime,
                                          int* passThroughView,
                                          int* passThroughInputNb)
{
    const HoldoutOutputEnum output = getHoldoutOutput();

    if (output == eHoldoutOutputDeep) {
        NativeEffectBase::getComponentsNeededAndProduced(time, view, comps, passThroughTime, passThroughView, passThroughInputNb);

        return;
    }

    *passThroughTime = time;
    *passThroughView = view;
    *passThroughInputNb = 0;

    std::list<ImageLayerDesc>& produced = (*comps)[-1];
    produced.clear();
    (*comps)[0].clear();
    (*comps)[1].clear();

    if (output == eHoldoutOutputMatte) {
        produced.push_back(ImageLayerDesc::getAlphaComponents());

        return;
    }

    if (getInput(0)) {
        getPresentLayers(time, view, 0, &produced);
    }
}

StatusEnum
DeepMerge::getPreferredMetadataAt(double time,
                                  ViewIdx view,
                                  NodeMetadata& metadata)
{
    // Fixed counts rather than A's layers at some frame, because metadata must not depend on the
    // current frame.
    switch (getHoldoutOutput()) {
    case eHoldoutOutputFlattened:
        metadata.setNComps(-1, 4);
        break;
    case eHoldoutOutputMatte:
        metadata.setNComps(-1, 1);
        break;
    case eHoldoutOutputDeep:
        return NativeEffectBase::getPreferredMetadataAt(time, view, metadata);
    }

    return eStatusOK;
}

StatusEnum
DeepMerge::getRegionOfDefinition(U64 hash,
                                 double time,
                                 const RenderScale& scale,
                                 ViewIdx view,
                                 RectD* rod)
{
    if (getOperation() == eOperationCombine) {
        return NativeEffectBase::getRegionOfDefinition(hash, time, scale, view, rod);
    }

    EffectInstancePtr a = getInput(0);
    if (!a) {
        return eStatusReplyDefault;
    }
    bool isProjectFormat = false;

    return a->getRegionOfDefinition_public(a->getRenderHash(), time, scale, view, rod, &isProjectFormat);
}

void
DeepMerge::getDeepLayers(double time,
                         ViewIdx view,
                         std::list<ImageLayerDesc>* layers)
{
    std::list<ImageLayerDesc> fromA;
    getPresentLayers(time, view, 0, &fromA);
    if (getOperation() == eOperationHoldout) {
        *layers = fromA;

        return;
    }

    std::list<ImageLayerDesc> fromB;
    getPresentLayers(time, view, 1, &fromB);
    if (fromA.empty() && fromB.empty()) {
        return;
    }

    // Going through channel names, rather than merging the layer lists, is what makes the colour
    // storage the narrowest one covering both inputs' colour: the render's channel union.
    std::vector<std::string> names;
    std::set<std::string> seen;
    for (int input = 0; input < 2; ++input) {
        const std::list<ImageLayerDesc>& inputLayers = (input == 0) ? fromA : fromB;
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

StatusEnum
DeepMerge::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr a = args.getInputDeepImage(0);
    const DeepImagePtr b = args.getInputDeepImage(1);

    if (!a && !b) {
        setPersistentMessage(eMessageTypeError, tr("Nothing to merge: neither input carries deep data.").toStdString());

        return eStatusFailed;
    }

    if (getOperation() == eOperationHoldout) {
        return renderHoldout(args, a, b, false);
    }

    return renderCombine(args, a, b);
}

StatusEnum
DeepMerge::pullDeepInput(const RenderActionArgs& args,
                         int inputNb,
                         DeepImagePtr* image)
{
    EffectInstancePtr input = getInput(inputNb);

    if (!input) {
        return eStatusOK;
    }

    RenderDeepRoIArgs deepArgs(args.time,
                               args.mappedScale,
                               args.mappedScale.toMipmapLevel(),
                               args.view,
                               args.byPassCache,
                               args.roi,
                               RectD(),
                               this,
                               args.time);
    // The deep input renders under the context this node requests it under, as an image input does.
    InputContextArgs inputContext(this, input, inputNb, args.time, args.view);
    inputContext.install();
    takeLastPullFresh();
    const RenderRoIRetCode deepCode = input->renderDeepRoI(deepArgs, image);
    if (takeLastPullFresh()) {
        getNode()->noteInputExecution(inputNb);
    }
    if ((deepCode != eRenderRoIRetCodeOk) || !*image) {
        return eStatusFailed;
    }

    return eStatusOK;
}

StatusEnum
DeepMerge::render(const RenderActionArgs& args)
{
    const HoldoutOutputEnum output = getHoldoutOutput();

    if (output == eHoldoutOutputDeep) {
        return NativeEffectBase::render(args);
    }

    DeepImagePtr a;
    DeepImagePtr b;
    if ((pullDeepInput(args, 0, &a) != eStatusOK) || (pullDeepInput(args, 1, &b) != eStatusOK)) {
        return eStatusFailed;
    }
    if (!a && !b) {
        setPersistentMessage(eMessageTypeError, tr("Nothing to merge: neither input carries deep data.").toStdString());

        return eStatusFailed;
    }

    DeepRenderActionArgs deepArgs;
    deepArgs.time = args.time;
    deepArgs.scale = args.mappedScale;
    deepArgs.mipmapLevel = args.mappedScale.toMipmapLevel();
    deepArgs.view = args.view;
    deepArgs.roi = args.roi;
    deepArgs.isSequentialRender = args.isSequentialRender;
    deepArgs.isRenderResponseToUserInteraction = args.isRenderResponseToUserInteraction;
    deepArgs.byPassCache = args.byPassCache;
    deepArgs.outputDeepImage = std::make_shared<DeepImage>(args.roi, args.mappedScale, args.view);
    if (a) {
        deepArgs.inputDeepImages[0][args.time] = a;
    }
    if (b) {
        deepArgs.inputDeepImages[1][args.time] = b;
    }

    const StatusEnum heldOut = renderHoldout(deepArgs, a, b, output == eHoldoutOutputMatte);
    if (heldOut != eStatusOK) {
        return heldOut;
    }

    const std::string alphaName = DeepLayers::channelName(ImageLayerDesc::getRGBAComponents(), 3);
    const ImageLayerDesc& rgba = ImageLayerDesc::getRGBAComponents();
    std::vector<DeepFlatten::FlattenTarget> targets;
    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        const ImageLayerDesc& plane = it->first;
        DeepFlatten::FlattenTarget target;
        target.dst = it->second;
        if (!target.dst || (target.dst->getBitDepth() != eImageBitDepthFloat)) {
            return eStatusFailed;
        }

        if (plane.isColorLayer()) {
            const std::bitset<4> planeBits = ImageLayerDesc::colorStorageBits(plane);
            for (int bit = 0; bit < 4; ++bit) {
                if (!planeBits[bit]) {
                    continue;
                }
                // The matte keeps alpha alone: a colour bit's empty name reads as zero.
                const bool keep = (output == eHoldoutOutputFlattened) || (bit == 3);
                target.channelNames.push_back(keep ? DeepLayers::channelName(rgba, bit) : std::string());
            }
        } else if (output == eHoldoutOutputFlattened) {
            for (int c = 0; c < plane.getNumComponents(); ++c) {
                target.channelNames.push_back(DeepLayers::channelName(plane, c));
            }
        }
        target.channelNames.resize((std::size_t)target.dst->getComponentsCount());
        targets.push_back(target);
    }

    if (targets.empty()) {
        clearPersistentMessage(false);

        return eStatusOK;
    }

    DeepPixelScratch scratch;
    DeepTidyWorkspace work;
    if (DeepFlatten::flattenLayersToImages(*deepArgs.outputDeepImage, args.roi, alphaName, targets, &scratch, &work) != eStatusOK) {
        setPersistentMessage(eMessageTypeError, tr("The held-out samples could not be flattened into the output layers.").toStdString());

        return eStatusFailed;
    }

    clearPersistentMessage(false);

    return eStatusOK;
} // DeepMerge::render

StatusEnum
DeepMerge::renderCombine(const DeepRenderActionArgs& args,
                         const DeepImagePtr& a,
                         const DeepImagePtr& b)
{
    std::set<std::string> names;
    for (int input = 0; input < 2; ++input) {
        const DeepImagePtr& image = (input == 0) ? a : b;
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
        setPersistentMessage(eMessageTypeError, tr("Nothing to merge: the deep data has no channels besides Z and ZBack.").toStdString());

        return eStatusFailed;
    }

    // Only the views handed to the fill pass carry this, and nothing this node does with them
    // reads it, so inputs with no alpha at all still have a well-formed index to report.
    int alphaChannelIndex = 0;
    for (std::size_t c = 0; c < channelNames.size(); ++c) {
        if (channelNames[c] == "A") {
            alphaChannelIndex = (int)c;
            break;
        }
    }

    DeepInputView inputA;
    DeepInputView inputB;
    inputA.init(a, channelNames);
    inputB.init(b, channelNames);

    clearPersistentMessage(false);

    // Two inputs' samples can overlap however sorted they each were; only one input on its own
    // stays as tidy as it came.
    const bool resultIsTidy = !(hasSamples(a) && hasSamples(b)) && (!hasSamples(a) || a->isTidy()) && (!hasSamples(b) || b->isTidy());

    return renderDeepTwoPass(args, channelNames, alphaChannelIndex, [&inputA, &inputB](int x, int y) -> U32 { return inputA.sampleCount(inputA.pixelIndex(x, y)) + inputB.sampleCount(inputB.pixelIndex(x, y)); }, [&inputA, &inputB](int x, int y, const MutableDeepPixelView& out) {
        int next = 0;

        appendSamples(inputA, inputA.pixelIndex(x, y), out, &next);
        appendSamples(inputB, inputB.pixelIndex(x, y), out, &next);
        if (out.numSamples > 1) {
            sortSamplesInPlace(out);
        } }, resultIsTidy);
} // DeepMerge::renderCombine

StatusEnum
DeepMerge::renderHoldout(const DeepRenderActionArgs& args,
                         const DeepImagePtr& a,
                         const DeepImagePtr& b,
                         bool alphaOnly)
{
    std::vector<std::string> channelNames;
    int alphaChannelIndex = -1;
    if (a) {
        for (std::map<std::string, DeepChannelBuffer>::const_iterator it = a->getChannels().begin(); it != a->getChannels().end(); ++it) {
            if (isDepthChannelName(it->first)) {
                continue;
            }
            if (it->first == "A") {
                alphaChannelIndex = (int)channelNames.size();
            }
            channelNames.push_back(it->first);
        }
    }

    if (channelNames.empty() || (alphaChannelIndex < 0)) {
        if (!hasSamples(a)) {
            // Nothing to hold out, so nothing depends on A's channel set: keep the output well
            // formed with alpha alone.
            channelNames.assign(1, "A");
            alphaChannelIndex = 0;
        } else {
            setPersistentMessage(eMessageTypeError, tr("Holdout needs an alpha channel on A.").toStdString());

            return eStatusFailed;
        }
    }

    if (alphaOnly) {
        // The matte output flattens alpha alone, so the other channels need no holdout work.
        channelNames.assign(1, "A");
        alphaChannelIndex = 0;
    }

    const DeepChannelBuffer* bAlphaBuffer = hasSamples(b) ? b->getChannel("A") : nullptr;
    if (hasSamples(b) && (!bAlphaBuffer || !bAlphaBuffer->data())) {
        setPersistentMessage(eMessageTypeError, tr("Holdout needs an alpha channel on B.").toStdString());

        return eStatusFailed;
    }
    const float* const bAlpha = bAlphaBuffer ? bAlphaBuffer->data() : nullptr;

    DeepInputView inputA;
    DeepInputView inputB;
    inputA.init(a, channelNames);
    inputB.init(bAlpha ? b : DeepImagePtr(), std::vector<std::string>());

    const auto aPixelView = [&inputA, alphaChannelIndex](std::ptrdiff_t index, HoldoutWorkspace* ws) -> DeepPixelView {
        const U64 offset = inputA.sampleOffset(index);
        DeepPixelView pixel;

        ws->aChannels.resize(inputA.channels.size());
        for (std::size_t c = 0; c < inputA.channels.size(); ++c) {
            ws->aChannels[c] = inputA.channels[c] + offset;
        }
        pixel.z = inputA.z + offset;
        pixel.zback = inputA.zback ? (inputA.zback + offset) : nullptr;
        pixel.channels = ws->aChannels.data();
        pixel.numChannels = (int)inputA.channels.size();
        pixel.alphaChannelIndex = alphaChannelIndex;
        pixel.numSamples = (int)inputA.sampleCount(index);

        return pixel;
    };

    // The matte only ever needs B's alpha: a single-channel view is all tidySamples() sees.
    const auto bPixelView = [&inputB, bAlpha](std::ptrdiff_t index, const float** alphaSlot) -> DeepPixelView {
        const U64 offset = inputB.sampleOffset(index);
        DeepPixelView pixel;

        *alphaSlot = bAlpha + offset;
        pixel.z = inputB.z + offset;
        pixel.zback = inputB.zback ? (inputB.zback + offset) : nullptr;
        pixel.channels = alphaSlot;
        pixel.numChannels = 1;
        pixel.alphaChannelIndex = 0;
        pixel.numSamples = (int)inputB.sampleCount(index);

        return pixel;
    };

    clearPersistentMessage(false);

    // Cutting A's samples at the matte's boundaries and scaling the pieces preserves their order
    // and keeps them from overlapping, so A's tidiness is the output's.
    const bool resultIsTidy = !hasSamples(a) || a->isTidy();

    return renderDeepTwoPass(args, channelNames, alphaChannelIndex, [&inputA, &inputB, &aPixelView, &bPixelView](int x, int y) -> U32 {
        const std::ptrdiff_t indexA = inputA.pixelIndex(x, y);
        const U32 countA = inputA.sampleCount(indexA);

        if (countA == 0) {
            return 0;
        }
        const std::ptrdiff_t indexB = inputB.pixelIndex(x, y);
        if (inputB.sampleCount(indexB) == 0) {
            return countA;
        }
        HoldoutWorkspace& ws = holdoutWorkspace();
        const float* alphaSlot = nullptr;
        DeepPixelOps::prepareHoldoutMatte(bPixelView(indexB, &alphaSlot), &ws.holdout);

        return (U32)DeepPixelOps::heldOutSampleCount(aPixelView(indexA, &ws), ws.holdout); }, [&inputA, &inputB, &aPixelView, &bPixelView](int x, int y, const MutableDeepPixelView& out) {
        const std::ptrdiff_t indexA = inputA.pixelIndex(x, y);

        if (inputA.sampleCount(indexA) == 0) {
            return;
        }
        HoldoutWorkspace& ws = holdoutWorkspace();
        const DeepPixelView aPixel = aPixelView(indexA, &ws);
        const std::ptrdiff_t indexB = inputB.pixelIndex(x, y);
        if (inputB.sampleCount(indexB) == 0) {
            for (int s = 0; s < aPixel.numSamples; ++s) {
                copySample(aPixel, s, out, s);
            }

            return;
        }
        const float* alphaSlot = nullptr;
        DeepPixelOps::prepareHoldoutMatte(bPixelView(indexB, &alphaSlot), &ws.holdout);
        DeepPixelOps::holdOutSamples(aPixel, &ws.holdout, out); }, resultIsTidy);
} // DeepMerge::renderHoldout

NATRON_NAMESPACE_EXIT
