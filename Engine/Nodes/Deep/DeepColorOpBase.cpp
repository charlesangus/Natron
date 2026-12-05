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

#include "DeepColorOpBase.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "Engine/DeepImage.h"
#include "Engine/DeepLayers.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NonTrappingMath.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kMaxAuxiliaryChannels = 3;

bool
isDeepDepthOrAlpha(const std::string& name)
{
    return (name == "A") || isDeepDepthChannelName(name);
}

// The channels of one selected layer a render rewrites. colorIn holds the input indices of the
// layer's first three channels, -1 for one the input lacks; each written channel pairs its index
// among the written channels with its input index and its index within the layer.
struct ProcessedLayer {
    int colorIn[3];
    std::vector<int> outIndex;
    std::vector<int> inIndex;
    std::vector<int> colorIndex;

    ProcessedLayer()
        : colorIn { -1, -1, -1 }
        , outIndex()
        , inIndex()
        , colorIndex()
    {
    }
};

// value blended with original by mask, the way the dissolve of a mix is: exactly value at a full
// mask, so that an infinite original does not turn the result into a NaN.
double
blendByMask(double value,
            double original,
            double mask)
{
    if (mask == 1.) {
        return value;
    }

    return sumOrInfinity(productOrInfinity(value, mask), productOrInfinity(original, 1. - mask));
}
} // anonymous namespace

DeepColorOpBase::DeepColorOpBase(NodePtr node)
    : NativeEffectBase(node)
    , _channels()
    , _unpremult()
    , _deepMask()
    , _invertDeepMask()
    , _unpremultDeepMask()
    , _maskInvert()
    , _mix()
{
}

DeepColorOpBase::~DeepColorOpBase()
{
}

void
DeepColorOpBase::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    initializeLeadingKnobs(page);

    KnobChannelSetPtr channels = createKnob<KnobChannelSet>(channelsKnobLabel());
    channels->setName(channelsKnobName());
    channels->setAnimationEnabled(false);
    {
        std::vector<ChannelSetRow> rgb(1);
        rgb[0].mode = ChannelSetRow::eModeLayer;
        rgb[0].layerOrPattern = channelsKnobDefaultLayer();
        channels->setDefaultValue(channels->encodeRows(rgb));
    }
    const bool createsLayers = channelsKnobCreatesLayers();
    if (createsLayers) {
        channels->setIsMetadataSlave(true);
    }
    channels->setHintToolTip(channelsKnobHint());
    page->addKnob(channels);
    _channels = channels;

    KnobBoolPtr unpremult = createKnob<KnobBool>(tr("Unpremult"));
    unpremult->setName(kDeepColorOpParamUnpremult);
    unpremult->setDefaultValue(true);
    unpremult->setHintToolTip(tr("Divide the processed channels by each sample's alpha before the operation and "
                                 "multiply them back afterwards. Deep samples are premultiplied, so this should "
                                 "nearly always be on. Samples whose alpha is zero are left unchanged."));
    page->addKnob(unpremult);
    _unpremult = unpremult;

    initializeColorOpKnobs(page);

    KnobChannelSelectPtr deepMask = createKnob<KnobChannelSelect>(tr("Deep Mask"));
    deepMask->setName(kDeepColorOpParamDeepMask);
    deepMask->setAnimationEnabled(false);
    deepMask->setDefaultValue(deepMask->encode(std::string()));
    deepMask->setAddNewLine(false);
    deepMask->setHintToolTip(tr("A channel of the Source's own samples limiting the effect sample by sample, or None. "
                                "A channel the Source lacks masks every sample out."));
    page->addKnob(deepMask);
    _deepMask = deepMask;

    KnobBoolPtr invertDeepMask = createKnob<KnobBool>(tr("Invert Deep Mask"));
    invertDeepMask->setName(kDeepColorOpParamInvertDeepMask);
    invertDeepMask->setDefaultValue(false);
    invertDeepMask->setAddNewLine(false);
    invertDeepMask->setHintToolTip(tr("Apply the effect where the deep mask is 0 rather than where it is 1."));
    page->addKnob(invertDeepMask);
    _invertDeepMask = invertDeepMask;

    KnobBoolPtr unpremultDeepMask = createKnob<KnobBool>(tr("Unpremult Deep Mask"));
    unpremultDeepMask->setName(kDeepColorOpParamUnpremultDeepMask);
    unpremultDeepMask->setDefaultValue(true);
    unpremultDeepMask->setHintToolTip(tr("Divide the deep mask channel by each sample's alpha before using it. A sample "
                                         "whose alpha is zero is then masked out."));
    page->addKnob(unpremultDeepMask);
    _unpremultDeepMask = unpremultDeepMask;

    // The side mask's channel and enable switch are the Mask input's own selectors, which the
    // host creates for every mask input; Invert Mask and Mix take the names it moves to the footer.
    KnobBoolPtr maskInvert = createKnob<KnobBool>(tr("Invert Mask"));
    maskInvert->setName(kOfxMaskInvertParamName);
    maskInvert->setDefaultValue(false);
    maskInvert->setHintToolTip(tr("Apply the effect where the side mask is 0 rather than where it is 1."));
    page->addKnob(maskInvert);
    _maskInvert = maskInvert;

    KnobDoublePtr mix = createKnob<KnobDouble>(tr("Mix"));
    mix->setName(kOfxMixParamName);
    mix->setDefaultValue(1.);
    mix->setMinimum(0.);
    mix->setMaximum(1.);
    mix->setDisplayMinimum(0.);
    mix->setDisplayMaximum(1.);
    mix->setIncrement(0.01);
    mix->setHintToolTip(tr("Dissolve between the Source at 0 and the full effect at 1."));
    page->addKnob(mix);
    _mix = mix;

    NodePtr node = getNode();
    if (node) {
        node->declareLayerKnob(channels, 0, createsLayers ? LayerKnobSpec::eRoleTarget : LayerKnobSpec::eRoleInputBound);
        node->declareLayerKnob(deepMask, 0, LayerKnobSpec::eRoleInputBound);
    }
} // DeepColorOpBase::initializeKnobs

void
DeepColorOpBase::initializeLeadingKnobs(const KnobPagePtr& /*page*/)
{
}

std::string
DeepColorOpBase::channelsKnobName() const
{
    return kDeepColorOpParamChannels;
}

QString
DeepColorOpBase::channelsKnobLabel() const
{
    return tr("Channels");
}

QString
DeepColorOpBase::channelsKnobHint() const
{
    return tr("The layers and channels of the Source's samples this node processes. A, Z and ZBack "
              "are never processed, and a channel past the third of a layer passes through.");
}

std::string
DeepColorOpBase::channelsKnobDefaultLayer() const
{
    return kNatronColorViewRGB;
}

bool
DeepColorOpBase::channelsKnobCreatesLayers() const
{
    return false;
}

std::vector<ResolvedLayer>
DeepColorOpBase::resolveChannels(double time,
                                 ViewIdx view,
                                 const std::list<ImageLayerDesc>& present,
                                 std::vector<std::string>* created) const
{
    KnobChannelSetPtr channelsKnob = _channels.lock();

    if (!channelsKnob) {
        return std::vector<ResolvedLayer>();
    }
    if (!channelsKnobCreatesLayers()) {
        return channelsKnob->resolve(present);
    }

    std::set<std::string> presentIDs;
    std::set<std::string> presentNames;
    for (std::list<ImageLayerDesc>::const_iterator it = present.begin(); it != present.end(); ++it) {
        presentIDs.insert(it->getLayerID());
        for (int c = 0; c < it->getNumComponents(); ++c) {
            presentNames.insert(DeepLayers::channelName(*it, c));
        }
    }

    // A project layer the Source carries under the same name resolves to the Source's own
    // channels; only the ones it lacks entirely can be created.
    std::list<ImageLayerDesc> candidates(present);
    std::list<ImageLayerDesc> registryPlanes;
    NodePtr node = getNode();
    if (node) {
        node->listLayersForKnob(channelsKnob, time, view, &registryPlanes);
    }
    for (std::list<ImageLayerDesc>::const_iterator it = registryPlanes.begin(); it != registryPlanes.end(); ++it) {
        if (!it->isColorLayer() && (presentIDs.count(it->getLayerID()) == 0)) {
            candidates.push_back(*it);
        }
    }

    const std::vector<ResolvedLayer> resolved = channelsKnob->resolve(candidates);
    std::set<std::string> seen;
    for (std::vector<ResolvedLayer>::const_iterator it = resolved.begin(); it != resolved.end(); ++it) {
        if (it->desc.isColorLayer() || (presentIDs.count(it->desc.getLayerID()) != 0)) {
            continue;
        }
        const int nComps = std::min(it->desc.getNumComponents(), 3);
        for (int c = 0; c < nComps; ++c) {
            const std::string name = DeepLayers::channelName(it->desc, c);
            if (it->isChannelSelected(c) && !name.empty() && !isDeepDepthOrAlpha(name) && (presentNames.count(name) == 0) && seen.insert(name).second) {
                created->push_back(name);
            }
        }
    }

    return resolved;
} // DeepColorOpBase::resolveChannels

void
DeepColorOpBase::getDeepLayers(double time,
                               ViewIdx view,
                               std::list<ImageLayerDesc>* layers)
{
    if (!getInput(0)) {
        return;
    }

    std::list<ImageLayerDesc> present;
    getPresentLayers(time, view, 0, &present);
    std::vector<std::string> created;
    resolveChannels(time, view, present, &created);
    if (created.empty()) {
        layers->insert(layers->end(), present.begin(), present.end());

        return;
    }

    std::vector<std::string> names;
    for (std::list<ImageLayerDesc>::const_iterator it = present.begin(); it != present.end(); ++it) {
        for (int c = 0; c < it->getNumComponents(); ++c) {
            names.push_back(DeepLayers::channelName(*it, c));
        }
    }
    names.insert(names.end(), created.begin(), created.end());
    DeepLayers::groupDeepChannels(names, layers);
}

bool
DeepColorOpBase::getAuxiliaryChannels(double /*time*/,
                                      ViewIdx /*view*/,
                                      const std::list<ImageLayerDesc>& /*present*/,
                                      std::vector<std::string>* /*names*/,
                                      QString* /*error*/) const
{
    return true;
}

StatusEnum
DeepColorOpBase::getRegionOfDefinition(U64 /*hash*/,
                                       double time,
                                       const RenderScale& scale,
                                       ViewIdx view,
                                       RectD* rod)
{
    EffectInstancePtr source = getInput(0);

    if (!source) {
        return eStatusReplyDefault;
    }
    bool isProjectFormat = false;

    return source->getRegionOfDefinition_public(source->getRenderHash(), time, scale, view, rod, &isProjectFormat);
}

KnobColorPtr
DeepColorOpBase::createDeepColorKnob(const KnobPagePtr& page,
                                     const std::string& name,
                                     const QString& label,
                                     const QString& hint,
                                     double defaultValue,
                                     double displayMin,
                                     double displayMax,
                                     ColorKnobRoleEnum role)
{
    KnobColorPtr knob = createKnob<KnobColor>(label, 3);

    knob->setName(name);
    knob->setHintToolTip(hint);
    for (int i = 0; i < 3; ++i) {
        knob->setDefaultValue(defaultValue, i);
        knob->setMinimum(-DBL_MAX, i);
        knob->setMaximum(DBL_MAX, i);
        knob->setDisplayMinimum(displayMin, i);
        knob->setDisplayMaximum(displayMax, i);
    }
    knob->setColorRole(role);
    page->addKnob(knob);

    return knob;
}

void
DeepColorOpBase::readDeepColorKnob(const KnobColorWPtr& knob,
                                   double time,
                                   double fallback,
                                   double values[3])
{
    KnobColorPtr locked = knob.lock();

    for (int i = 0; i < 3; ++i) {
        values[i] = locked ? locked->getValueAtTime(time, i) : fallback;
    }
}

bool
DeepColorOpBase::readBoolKnob(const KnobBoolWPtr& knob,
                              double time,
                              bool fallback)
{
    KnobBoolPtr locked = knob.lock();

    return locked ? (bool)locked->getValueAtTime(time) : fallback;
}

double
DeepColorOpBase::mixAt(double time) const
{
    KnobDoublePtr mix = _mix.lock();

    if (!mix) {
        return 1.;
    }
    const double value = mix->getValueAtTime(time);

    // The quiet comparison takes a NaN mix to 0 without raising the invalid exception debug builds trap.
    return std::isgreater(value, 0.) ? std::min(value, 1.) : 0.;
}

Route
DeepColorOpBase::route(double time,
                       ViewIdx view)
{
    if (getInput(0) && (mixAt(time) == 0.)) {
        if (channelsKnobCreatesLayers()) {
            std::list<ImageLayerDesc> present;
            getPresentLayers(time, view, 0, &present);
            std::vector<std::string> created;
            resolveChannels(time, view, present, &created);
            if (!created.empty()) {
                return Route::none();
            }
        }

        return Route::input(0, time);
    }

    return Route::none();
}

// The float image of layer that the Mask input renders over this render's window. NULL, with
// *failed left alone, when the input is not connected or has nothing over that window.
ImagePtr
DeepColorOpBase::renderSideMask(const ImageLayerDesc& layer,
                                const DeepRenderActionArgs& args,
                                bool* failed)
{
    EffectInstancePtr mask = getInput(1);

    if (!mask || (layer.getNumComponents() == 0)) {
        return ImagePtr();
    }

    std::list<ImageLayerDesc> components;
    components.push_back(layer);
    RenderRoIArgs roiArgs(args.time,
                          args.scale,
                          args.mipmapLevel,
                          args.view,
                          args.byPassCache,
                          args.roi,
                          RectD(),
                          components,
                          eImageBitDepthFloat,
                          false /*calledFromGetImage*/,
                          this,
                          eStorageModeRAM,
                          args.time);
    std::map<ImageLayerDesc, ImagePtr> layers;
    if (mask->renderRoI(roiArgs, &layers) != eRenderRoIRetCodeOk) {
        *failed = true;

        return ImagePtr();
    }

    std::map<ImageLayerDesc, ImagePtr>::const_iterator found = layers.find(layer);
    if (found == layers.end()) {
        found = layers.begin();
    }
    if ((found == layers.end()) || !found->second || (found->second->getBitDepth() != eImageBitDepthFloat)) {
        return ImagePtr();
    }

    return found->second;
}

StatusEnum
DeepColorOpBase::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr input = getInput(0) ? args.getInputDeepImage(0) : DeepImagePtr();

    if (!input) {
        setPersistentMessage(eMessageTypeError, tr("No deep data to process: nothing is connected to Source.").toStdString());

        return eStatusFailed;
    }
    clearPersistentMessage(false);

    const double mix = mixAt(args.time);

    std::map<std::string, int> inIndexOf;
    for (std::map<std::string, DeepChannelBuffer>::const_iterator it = input->getChannels().begin(); it != input->getChannels().end(); ++it) {
        if ((it->first == "Z") || (it->first == "ZBack")) {
            continue;
        }
        const int index = (int)inIndexOf.size();
        inIndexOf[it->first] = index;
    }
    auto inIndexFor = [&inIndexOf](const std::string& name) -> int {
        const std::map<std::string, int>::const_iterator found = inIndexOf.find(name);

        return (found == inIndexOf.end()) ? -1 : found->second;
    };

    std::list<ImageLayerDesc> present;
    getPresentLayers(args.time, args.view, 0, &present);
    std::vector<std::string> created;
    const std::vector<ResolvedLayer> resolved = resolveChannels(args.time, args.view, present, &created);
    const std::set<std::string> createdSet(created.begin(), created.end());

    std::vector<int> auxiliaryIn;
    {
        std::vector<std::string> auxiliaryNames;
        QString error;
        bool found = getAuxiliaryChannels(args.time, args.view, present, &auxiliaryNames, &error);
        if (auxiliaryNames.size() > (std::size_t)kMaxAuxiliaryChannels) {
            auxiliaryNames.resize(kMaxAuxiliaryChannels);
        }
        for (std::size_t i = 0; found && (i < auxiliaryNames.size()); ++i) {
            const int index = inIndexFor(auxiliaryNames[i]);
            if (index < 0) {
                error = tr("The Source has no channel %1.").arg(QString::fromStdString(auxiliaryNames[i]));
                found = false;
            }
            auxiliaryIn.push_back(index);
        }
        if (!found) {
            setPersistentMessage(eMessageTypeError, error.toStdString());

            return renderDeepReshapingChannels(args, input, std::vector<std::string>(), created);
        }
    }

    std::vector<std::string> channelsToWrite;
    std::vector<ProcessedLayer> processed;
    {
        std::set<std::string> taken;
        for (std::vector<ResolvedLayer>::const_iterator it = resolved.begin(); it != resolved.end(); ++it) {
            ProcessedLayer layer;
            const int nComps = std::min(it->desc.getNumComponents(), 3);
            for (int c = 0; c < nComps; ++c) {
                const std::string name = DeepLayers::channelName(it->desc, c);
                layer.colorIn[c] = name.empty() ? -1 : inIndexFor(name);
                const bool isCreated = (layer.colorIn[c] < 0) && (createdSet.count(name) != 0);
                if (!it->isChannelSelected(c) || name.empty() || isDeepDepthOrAlpha(name) || ((layer.colorIn[c] < 0) && !isCreated) || !taken.insert(name).second) {
                    continue;
                }
                layer.outIndex.push_back((int)channelsToWrite.size());
                layer.inIndex.push_back(layer.colorIn[c]);
                layer.colorIndex.push_back(c);
                channelsToWrite.push_back(name);
            }
            if (!layer.outIndex.empty()) {
                processed.push_back(layer);
            }
        }
    }
    if (channelsToWrite.empty()) {
        return renderDeepReshapingChannels(args, input, std::vector<std::string>(), created);
    }

    KnobBoolPtr unpremultKnob = _unpremult.lock();
    KnobBoolPtr invertDeepMaskKnob = _invertDeepMask.lock();
    KnobBoolPtr unpremultDeepMaskKnob = _unpremultDeepMask.lock();
    KnobBoolPtr maskInvertKnob = _maskInvert.lock();
    const bool unpremult = unpremultKnob && unpremultKnob->getValueAtTime(args.time);
    const bool invertDeepMask = invertDeepMaskKnob && invertDeepMaskKnob->getValueAtTime(args.time);
    const bool unpremultDeepMask = unpremultDeepMaskKnob && unpremultDeepMaskKnob->getValueAtTime(args.time);
    const bool invertSideMask = maskInvertKnob && maskInvertKnob->getValueAtTime(args.time);

    bool doDeepMask = false;
    int deepMaskIn = -1;
    {
        KnobChannelSelectPtr deepMaskKnob = _deepMask.lock();
        if (deepMaskKnob && !deepMaskKnob->isNone()) {
            doDeepMask = true;
            ImageLayerDesc layer;
            int index = -1;
            if (deepMaskKnob->resolve(present, &layer, &index) && (index >= 0)) {
                deepMaskIn = inIndexFor(DeepLayers::channelName(layer, index));
            }
        }
    }

    const DeepColorOpPtr op = makeColorOp(args.time, args.view);
    if (!op) {
        return eStatusFailed;
    }
    const DeepColorOp* const colorOp = op.get();
    if (colorOp->passesThrough()) {
        return renderDeepReshapingChannels(args, input, std::vector<std::string>(), created);
    }

    // The side mask is fetched before any image is locked: fetching renders upstream, which may
    // write into a cached image this render would otherwise already hold a read lock on.
    ImagePtr sideMask;
    int sideMaskChannel = -1;
    if (getInput(1) && isMaskEnabled(1)) {
        std::list<ImageLayerDesc> maskPresent;
        getPresentLayers(args.time, args.view, 1, &maskPresent);
        ImageLayerDesc maskLayer;
        sideMaskChannel = getMaskChannel(1, maskPresent, &maskLayer);
        if (sideMaskChannel >= 0) {
            bool failed = false;
            sideMask = renderSideMask(maskLayer, args, &failed);
            if (failed) {
                return eStatusFailed;
            }
        }
    }
    // A connected, enabled mask with a channel that renders nothing over the window is black there.
    const bool doSideMask = (sideMaskChannel >= 0);
    bool stretchSideMask = false;
    if (doSideMask) {
        EffectInstancePtr maskInput = getInput(1);
        const NodeMetadataConstPtr maskMetadata = maskInput ? maskInput->getRenderMetadata(args.time, args.view) : NodeMetadataConstPtr();
        stretchSideMask = !maskMetadata || (maskMetadata->getEdgeMode() == EdgeMode::Stretch);
    }
    std::shared_ptr<Image::ReadAccess> sideMaskAccess;
    RectI sideMaskBounds;
    int sideMaskComps = 0;
    if (sideMask) {
        sideMaskAccess = std::make_shared<Image::ReadAccess>(sideMask.get());
        sideMaskBounds = sideMask->getBounds();
        sideMaskComps = (int)sideMask->getComponentsCount();
    }
    if (sideMaskChannel >= sideMaskComps) {
        sideMaskAccess.reset();
    }

    const bool mapsSampleColor = colorOp->mapsSampleColor();
    const bool readsAuxiliary = !mapsSampleColor && !auxiliaryIn.empty();
    const bool readsSampleColor = mapsSampleColor || (colorOp->readsSampleColor() && !readsAuxiliary);

    return renderDeepFromInput(args, input, channelsToWrite, -1, [&](int x, int y, const DeepPixelView& in, const MutableDeepPixelView& out) {
        double side = 1.;
        if (doSideMask) {
            side = 0.;
            if (sideMaskAccess && !sideMaskBounds.isNull()) {
                int px = x;
                int py = y;
                if (stretchSideMask) {
                    px = std::max(sideMaskBounds.x1, std::min(px, sideMaskBounds.x2 - 1));
                    py = std::max(sideMaskBounds.y1, std::min(py, sideMaskBounds.y2 - 1));
                }
                if (sideMaskBounds.contains(px, py)) {
                    const float* const pixel = (const float*)sideMaskAccess->pixelAt(px, py);
                    if (pixel) {
                        const double v = pixel[sideMaskChannel];
                        side = std::isless(v, 0.) ? 0. : (std::isgreater(v, 1.) ? 1. : v);
                    }
                }
            }
            if (invertSideMask) {
                side = 1. - side;
            }
        }
        const float* const alphaData = ((in.alphaChannelIndex >= 0) && (unpremult || unpremultDeepMask || readsAuxiliary)) ? in.channels[in.alphaChannelIndex] : nullptr;
        double auxiliary[kMaxAuxiliaryChannels];

        for (int s = 0; s < in.numSamples; ++s) {
            const double alpha = alphaData ? (double)alphaData[s] : 1.;

            double deep = 1.;
            if (doDeepMask) {
                deep = 0.;
                if (deepMaskIn >= 0) {
                    deep = in.channels[deepMaskIn][s];
                    if (unpremultDeepMask) {
                        deep = (alpha != 0.) ? quotientOrInfinity(deep, alpha) : 0.;
                    }
                    if (invertDeepMask) {
                        deep = differenceOrInfinity(1., deep);
                    }
                }
            }
            const double mask = productOrInfinity(productOrInfinity(mix, side), deep);
            const bool passThrough = (side == 0.) || (deep == 0.) || (unpremult && (alpha == 0.));
            double auxiliaryData = 0.;
            if (readsAuxiliary && !passThrough) {
                for (std::size_t i = 0; i < auxiliaryIn.size(); ++i) {
                    auxiliary[i] = in.channels[auxiliaryIn[i]][s];
                }
                auxiliaryData = colorOp->perSampleAuxiliary(auxiliary, (int)auxiliaryIn.size(), alpha);
            }

            for (std::size_t l = 0; l < processed.size(); ++l) {
                const ProcessedLayer& layer = processed[l];
                if (passThrough) {
                    for (std::size_t c = 0; c < layer.outIndex.size(); ++c) {
                        out.channels[layer.outIndex[c]][s] = (layer.inIndex[c] >= 0) ? in.channels[layer.inIndex[c]][s] : 0.f;
                    }
                    continue;
                }
                double perSampleData = auxiliaryData;
                double mapped[3] = { 0., 0., 0. };
                if (readsSampleColor) {
                    double color[3];
                    for (int k = 0; k < 3; ++k) {
                        const double v = (layer.colorIn[k] >= 0) ? (double)in.channels[layer.colorIn[k]][s] : 0.;
                        color[k] = unpremult ? quotientOrInfinity(v, alpha) : v;
                    }
                    if (mapsSampleColor) {
                        colorOp->mapSampleColor(color, mapped);
                    } else {
                        perSampleData = colorOp->perSample(color);
                    }
                }
                for (std::size_t c = 0; c < layer.outIndex.size(); ++c) {
                    const double original = (layer.inIndex[c] >= 0) ? (double)in.channels[layer.inIndex[c]][s] : 0.;
                    const double value = unpremult ? quotientOrInfinity(original, alpha) : original;
                    const double mappedValue = mapsSampleColor ? mapped[layer.colorIndex[c]] : colorOp->perChannel(value, layer.colorIndex[c], perSampleData);
                    double result = blendByMask(mappedValue, value, mask);
                    if (unpremult) {
                        result = productOrInfinity(result, alpha);
                    }
                    out.channels[layer.outIndex[c]][s] = knobValueAsFloat(result);
                }
            }
        }
    });
} // DeepColorOpBase::renderDeep

NATRON_NAMESPACE_EXIT
