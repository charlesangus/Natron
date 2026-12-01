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

#include "DeepShuffle.h"

#include <list>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepLayers.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobShuffleMap.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Channel/Shuffle.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

namespace {

bool
isDepthChannel(const std::string& name)
{
    return (name == "Z") || (name == "ZBack");
}

bool
findLayer(const std::list<ImageLayerDesc>& layers,
          const std::string& layerID,
          ImageLayerDesc* found)
{
    for (std::list<ImageLayerDesc>::const_iterator it = layers.begin(); it != layers.end(); ++it) {
        if (it->getLayerID() == layerID) {
            if (found) {
                *found = *it;
            }

            return true;
        }
    }

    return false;
}

// The colour view a layer ID stands for on a deep stream, whose colour channels are the bare
// R, G, B and A whatever view names them; empty for any other layer.
std::string
colorViewOf(const std::string& layerID)
{
    if (ImageLayerDesc::isColorViewID(layerID)) {
        return layerID;
    }

    return ImageLayerDesc::isColorLayer(layerID) ? std::string(kNatronColorViewRGBA) : std::string();
}

std::string
colorBitName(int bit)
{
    static const char* const kBitNames[4] = { "R", "G", "B", "A" };

    return ((bit >= 0) && (bit < 4)) ? std::string(kBitNames[bit]) : std::string();
}

// The deep channel layerID's channel index names, desc being what resolveLayer() gave for it.
std::string
deepChannelName(const std::string& layerID,
                const ImageLayerDesc& desc,
                int index)
{
    const std::string view = colorViewOf(layerID);

    if (!view.empty()) {
        return colorBitName(ImageLayerDesc::colorViewChannelBit(view, index));
    }

    return DeepLayers::channelName(desc, index);
}

std::string
planeChannelName(const ImageLayerDesc& layer,
                 int index)
{
    const std::vector<std::string>& channels = layer.getChannels();

    return ((index >= 0) && (index < (int)channels.size())) ? channels[index] : std::string();
}

std::string
depthChannelName(int index)
{
    return (index == 0) ? std::string("Z") : ((index == 1) ? std::string("ZBack") : std::string());
}
} // namespace

DeepShuffle::DeepShuffle(NodePtr node)
    : NativeEffectBase(node)
    , ShuffleMapHolder()
    , _registrySignatureMutex()
    , _registrySignature()
{
}

DeepShuffle::~DeepShuffle()
{
}

void
DeepShuffle::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobLayerSelectPtr in1 = createKnob<KnobLayerSelect>(tr("In 1"));
    configureLayerSelect(in1, kShuffleParamIn1, true, false);
    in1->setHintToolTip(tr("The layer of the Source the first slot reads; deep reads each sample's front and back "
                           "depths. A layer the input no longer has stays selected and is marked \"(not in input)\"."));
    page->addKnob(in1);
    _in1 = in1;

    KnobLayerSelectPtr in2 = createKnob<KnobLayerSelect>(tr("In 2"));
    configureLayerSelect(in2, kShuffleParamIn2, true, true);
    in2->setHintToolTip(tr("The layer of the Source the second slot reads, or None; deep reads each sample's front "
                           "and back depths."));
    page->addKnob(in2);
    _in2 = in2;

    KnobLayerSelectPtr out1 = createKnob<KnobLayerSelect>(tr("Out 1"));
    configureLayerSelect(out1, kShuffleParamOut1, false, false);
    out1->setHintToolTip(tr("The first layer this node writes. Choosing \"New layer...\" creates a project layer; "
                            "a channel the Source lacks is added to every sample."));
    page->addKnob(out1);
    _out1 = out1;

    KnobLayerSelectPtr out2 = createKnob<KnobLayerSelect>(tr("Out 2"));
    configureLayerSelect(out2, kShuffleParamOut2, true, true);
    out2->setHintToolTip(tr("The second layer this node writes, or None. The same layer as Out 1, or a colour layer "
                            "sharing a channel with Out 1's (alpha with rgba), counts as None; rgb and alpha merge."));
    page->addKnob(out2);
    _out2 = out2;

    // Built directly rather than through AppManager::createKnob() so the node does not
    // depend on the knob factory knowing this type.
    std::shared_ptr<KnobShuffleMap> mapping(new KnobShuffleMap(this, tr("Mapping").toStdString(), 1, true));
    mapping->populate();
    addKnob(mapping);
    mapping->setName(kShuffleParamMapping);
    mapping->setAnimationEnabled(false);
    mapping->setHintToolTip(tr("The source of every output channel: a slot channel, 0 or 1, applied to every deep "
                               "sample. An output channel with no source reads the same channel of its own slot, "
                               "or 0 when that slot is None. Between rgba, rgb, alpha and xy the same channel means "
                               "the same colour channel (alpha reads rgba's A), and a colour channel the Source does "
                               "not have reads 0. Reading any other layer or channel the Source does not have is an "
                               "error: set that output channel to 0 or 1 instead."));
    page->addKnob(mapping);
    _mapping = mapping;

    NodePtr node = getNode();
    if (node) {
        node->declareLayerKnob(in1, 0, LayerKnobSpec::eRoleInputBound);
        node->declareLayerKnob(in2, 0, LayerKnobSpec::eRoleInputBound);
        node->addLayerKnobExtraLayer(in1, depthLayer());
        node->addLayerKnobExtraLayer(in2, depthLayer());
        node->declareLayerKnob(out1, -1, LayerKnobSpec::eRoleTarget);
        node->declareLayerKnob(out2, -1, LayerKnobSpec::eRoleTarget);
    }

    refreshSubLabel();
} // DeepShuffle::initializeKnobs

ImageLayerDesc
DeepShuffle::depthLayer()
{
    std::vector<std::string> channels;
    channels.push_back("front");
    channels.push_back("back");

    return ImageLayerDesc(kDeepShuffleDepthLayer, channels);
}

bool
DeepShuffle::resolveLayer(const std::string& layerID,
                          const std::list<ImageLayerDesc>& present,
                          bool asSource,
                          ImageLayerDesc* desc) const
{
    const std::string view = colorViewOf(layerID);

    if (!view.empty()) {
        *desc = ImageLayerDesc::getColorView(view);

        return true;
    }
    if (findLayer(present, layerID, desc)) {
        return true;
    }

    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (project && project->findLayer(layerID, desc)) {
        return true;
    }
    // The depths are read-only, so only the source slots can name them.
    if (asSource && layerID == kDeepShuffleDepthLayer) {
        *desc = depthLayer();

        return true;
    }

    return false;
}

bool
DeepShuffle::resolveWrites(double time,
                           ViewIdx view,
                           std::vector<ChannelWrite>* writes,
                           std::string* message)
{
    writes->clear();

    const bool connected = (bool)getInput(0);
    std::list<ImageLayerDesc> present;
    if (connected) {
        getPresentLayers(time, view, 0, &present);
    }
    std::shared_ptr<KnobShuffleMap> mapping = _mapping.lock();
    std::set<std::string> taken;

    for (int outSlot = 1; outSlot <= 2; ++outSlot) {
        const std::string outLayer = getOutputLayer(outSlot);
        ImageLayerDesc outDesc;
        if (outLayer.empty() || !resolveLayer(outLayer, present, false, &outDesc)) {
            continue;
        }

        for (int c = 0; c < outDesc.getNumComponents(); ++c) {
            ChannelWrite write;
            write.name = deepChannelName(outLayer, outDesc, c);
            // The depths are each sample's position, never a layer's channel to shuffle into.
            if (write.name.empty() || isDepthChannel(write.name) || !taken.insert(write.name).second) {
                continue;
            }

            const ShuffleSource src = getEffectiveSource(outSlot, c, time, view);
            const std::string slotLayer = (src.kind == ShuffleSource::eInput) ? getSlotLayer(src.slot) : std::string();
            if (src.kind == ShuffleSource::eOne) {
                write.kind = ChannelWrite::eOne;
            } else if (!slotLayer.empty()) {
                const std::string slotView = colorViewOf(slotLayer);
                ImageLayerDesc slotDesc;
                if (!slotView.empty()) {
                    write.source = colorBitName(ImageLayerDesc::colorViewChannelBit(slotView, src.index));
                } else if (findLayer(present, slotLayer, &slotDesc)) {
                    write.source = DeepLayers::channelName(slotDesc, src.index);
                } else if (slotLayer == kDeepShuffleDepthLayer) {
                    write.source = depthChannelName(src.index);
                }
                if (!write.source.empty()) {
                    write.kind = ChannelWrite::eChannel;
                } else if (slotView.empty() && connected) {
                    if (message) {
                        std::string channelName;
                        ImageLayerDesc named;
                        if (resolveLayer(slotLayer, present, true, &named)) {
                            channelName = planeChannelName(named, src.index);
                        }
                        // An implicit source reads the output channel's own index, so when the
                        // slot's layer is unknown or narrower that channel's name is the one
                        // the user expects.
                        if (channelName.empty() && (!mapping || !mapping->hasExplicitSource(outSlot, c))) {
                            channelName = planeChannelName(outDesc, c);
                        }
                        *message = "Channel " + slotLayer
                            + (channelName.empty() ? std::string() : ("." + channelName))
                            + " is not in the " + getInputLabel(0) + " input";
                    }

                    return false;
                }
            }
            writes->push_back(write);
        }
    }

    return true;
} // DeepShuffle::resolveWrites

bool
DeepShuffle::knobChanged(KnobI* k,
                         ValueChangedReasonEnum /*reason*/,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    if (isSlotOrOutputKnob(k)) {
        refreshSubLabel();

        return true;
    }
    if (isMappingKnob(k)) {
        refreshSubLabel();
    }

    return false;
}

void
DeepShuffle::onChannelsSelectorRefreshed()
{
    NodePtr node = getNode();
    AppInstancePtr app = getApp();
    if (!node || !app) {
        return;
    }

    const KnobLayerSelectPtr knobs[4] = { _in1.lock(), _in2.lock(), _out1.lock(), _out2.lock() };
    std::string signature;
    for (int i = 0; i < 4; ++i) {
        if (!knobs[i]) {
            continue;
        }
        std::list<ImageLayerDesc> planes;
        node->listLayersForKnob(knobs[i], app->getTimeLine()->currentFrame(), ViewIdx(0), &planes);
        for (std::list<ImageLayerDesc>::const_iterator it = planes.begin(); it != planes.end(); ++it) {
            signature += it->getLayerID() + ":" + std::to_string(it->getNumComponents()) + ";";
        }
        signature += "|";
    }

    {
        std::lock_guard<std::mutex> lock(_registrySignatureMutex);
        if (signature == _registrySignature) {
            return;
        }
        _registrySignature = signature;
    }
    node->markHashDirty();
}

void
DeepShuffle::appendNodeContentHash(ContentHasher& h) const
{
    std::lock_guard<std::mutex> lock(_registrySignatureMutex);
    h.appendString(_registrySignature);
}

void
DeepShuffle::onKnobsLoaded()
{
    refreshSubLabel();
}

int
DeepShuffle::outputChannelCount(const std::string& layerID,
                                double time,
                                ViewIdx view) const
{
    std::list<ImageLayerDesc> present;
    if (getInput(0)) {
        // getPresentLayers() only reads, but is not declared const.
        const_cast<DeepShuffle*>(this)->getPresentLayers(time, view, 0, &present);
    }
    ImageLayerDesc desc;

    return resolveLayer(layerID, present, false, &desc) ? desc.getNumComponents() : -1;
}

void
DeepShuffle::refreshSubLabel()
{
    AppInstancePtr app = getApp();

    setSublabel(buildShuffleSubLabel(app ? app->getTimeLine()->currentFrame() : 0., ViewIdx(0)));
}

void
DeepShuffle::getDeepLayers(double time,
                           ViewIdx view,
                           std::list<ImageLayerDesc>* layers)
{
    if (!getInput(0)) {
        return;
    }

    std::list<ImageLayerDesc> present;
    getPresentLayers(time, view, 0, &present);

    std::vector<std::string> names;
    std::set<std::string> taken;
    for (std::list<ImageLayerDesc>::const_iterator it = present.begin(); it != present.end(); ++it) {
        for (int c = 0; c < it->getNumComponents(); ++c) {
            const std::string name = DeepLayers::channelName(*it, c);
            if (!name.empty() && taken.insert(name).second) {
                names.push_back(name);
            }
        }
    }

    // A mapping the Source cannot feed fails the render, so it adds no channel.
    std::vector<ChannelWrite> writes;
    if (!resolveWrites(time, view, &writes, NULL)) {
        writes.clear();
    }
    for (std::size_t i = 0; i < writes.size(); ++i) {
        if (taken.insert(writes[i].name).second) {
            names.push_back(writes[i].name);
        }
    }

    DeepLayers::groupDeepChannels(names, layers);
}

StatusEnum
DeepShuffle::getRegionOfDefinition(U64 /*hash*/,
                                   double time,
                                   const RenderScale& scale,
                                   ViewIdx view,
                                   RectD* rod)
{
    EffectInstancePtr input = getInput(0);

    if (!input) {
        return eStatusReplyDefault;
    }
    bool isProjectFormat = false;

    return input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, rod, &isProjectFormat);
}

Route
DeepShuffle::route(double time,
                   ViewIdx view)
{
    if (!getInput(0)) {
        return Route::none();
    }

    std::vector<ChannelWrite> writes;
    if (!resolveWrites(time, view, &writes, NULL)) {
        return Route::none();
    }
    std::list<ImageLayerDesc> present;
    getPresentLayers(time, view, 0, &present);
    for (std::size_t i = 0; i < writes.size(); ++i) {
        const ChannelWrite& write = writes[i];
        if ((write.kind != ChannelWrite::eChannel) || (write.source != write.name) || !DeepLayers::findChannel(write.name, present, NULL, NULL)) {
            return Route::none();
        }
    }

    // renderDeep() never runs for an identity, so an error it posted for an earlier mapping
    // would otherwise stay on a node that now renders.
    clearPersistentMessage(false);

    return Route::input(0, time);
}

StatusEnum
DeepShuffle::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr input = getInput(0) ? args.getInputDeepImage(0) : DeepImagePtr();

    if (!input) {
        setPersistentMessage(eMessageTypeError, tr("No deep data to shuffle: nothing is connected to Source.").toStdString());

        return eStatusFailed;
    }

    std::vector<ChannelWrite> writes;
    std::string message;
    if (!resolveWrites(args.time, args.view, &writes, &message)) {
        setPersistentMessage(eMessageTypeError, message);

        return eStatusFailed;
    }
    clearPersistentMessage(false);
    if (writes.empty()) {
        return renderDeepReshapingChannels(args, input, std::vector<std::string>(), std::vector<std::string>());
    }

    // Indices into the rewrite's input view, which lists the input's channels in
    // DeepImage::getChannels() order without the depths.
    std::map<std::string, int> inputIndex;
    for (std::map<std::string, DeepChannelBuffer>::const_iterator it = input->getChannels().begin(); it != input->getChannels().end(); ++it) {
        if (!isDepthChannel(it->first)) {
            const int index = (int)inputIndex.size();
            inputIndex[it->first] = index;
        }
    }

    std::vector<std::string> channelsToWrite(writes.size());
    std::vector<int> sourceIndex(writes.size(), -1);
    std::vector<int> sourceDepth(writes.size(), -1);
    std::vector<float> constant(writes.size(), 0.f);
    int alphaChannelIndex = -1;
    for (std::size_t c = 0; c < writes.size(); ++c) {
        channelsToWrite[c] = writes[c].name;
        if (writes[c].name == "A") {
            alphaChannelIndex = (int)c;
        }
        if (writes[c].kind == ChannelWrite::eOne) {
            constant[c] = 1.f;
        } else if (writes[c].kind == ChannelWrite::eChannel) {
            const std::map<std::string, int>::const_iterator found = inputIndex.find(writes[c].source);
            if (found != inputIndex.end()) {
                sourceIndex[c] = found->second;
            } else if (isDepthChannel(writes[c].source)) {
                sourceDepth[c] = (writes[c].source == "Z") ? 0 : 1;
            }
        }
    }

    return renderDeepFromInput(args, input, channelsToWrite, alphaChannelIndex, [&sourceIndex, &sourceDepth, &constant](int /*x*/, int /*y*/, const DeepPixelView& in, const MutableDeepPixelView& out) {
        for (int c = 0; c < out.numChannels; ++c) {
            float* const dst = out.channels[c];
            if (sourceIndex[c] >= 0) {
                const float* const src = in.channels[sourceIndex[c]];
                for (int s = 0; s < in.numSamples; ++s) {
                    dst[s] = src[s];
                }
            } else if (sourceDepth[c] == 0) {
                for (int s = 0; s < in.numSamples; ++s) {
                    dst[s] = in.z[s];
                }
            } else if (sourceDepth[c] == 1) {
                for (int s = 0; s < in.numSamples; ++s) {
                    dst[s] = in.zbackAt(s);
                }
            } else {
                for (int s = 0; s < in.numSamples; ++s) {
                    dst[s] = constant[c];
                }
            }
        } });
} // DeepShuffle::renderDeep

NATRON_NAMESPACE_EXIT
