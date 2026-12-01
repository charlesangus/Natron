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

#include "DeepConstant.h"

#include <algorithm>
#include <bitset>
#include <cfloat>
#include <cmath>
#include <set>
#include <string>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepLayers.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

namespace {
KnobColorPtr
createColorKnob(EffectInstance* effect,
                const KnobPagePtr& page,
                const QString& label,
                const char* name,
                const QString& hint,
                double defaultValue)
{
    KnobColorPtr knob = AppManager::createKnob<KnobColor>(effect, label.toStdString(), 4);

    knob->setName(name);
    knob->setHintToolTip(hint.toStdString());
    for (int i = 0; i < 4; ++i) {
        knob->setDefaultValue(defaultValue, i);
        knob->setMinimum(-DBL_MAX, i);
        knob->setMaximum(DBL_MAX, i);
        knob->setDisplayMinimum(0., i);
        knob->setDisplayMaximum(1., i);
    }
    page->addKnob(knob);

    return knob;
}

KnobDoublePtr
createDepthKnob(EffectInstance* effect,
                const KnobPagePtr& page,
                const QString& label,
                const char* name,
                const QString& hint,
                double defaultValue)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(effect, label.toStdString(), 1);

    knob->setName(name);
    knob->setHintToolTip(hint.toStdString());
    knob->setDefaultValue(defaultValue);
    knob->setMinimum(-DBL_MAX);
    knob->setMaximum(DBL_MAX);
    knob->setDisplayMinimum(0.);
    knob->setDisplayMaximum(100.);
    page->addKnob(knob);

    return knob;
}
} // anonymous namespace

DeepConstant::DeepConstant(NodePtr node)
    : NativeEffectBase(node)
    , _channels()
    , _colorFront()
    , _colorBack()
    , _formatSize()
    , _formatPar()
    , _splitAlphaMode()
    , _front()
    , _back()
    , _samples()
    , _registrySignatureMutex()
    , _registrySignature()
{
}

DeepConstant::~DeepConstant()
{
}

void
DeepConstant::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobChannelSetPtr channels = createKnob<KnobChannelSet>(tr("Channels"));
    channels->setName(kDeepConstantParamChannels);
    channels->setAnimationEnabled(false);
    channels->setIsMetadataSlave(true);
    {
        std::vector<ChannelSetRow> rgba(1);
        rgba[0].mode = ChannelSetRow::eModeLayer;
        rgba[0].layerOrPattern = kNatronColorViewRGBA;
        channels->setDefaultValue(channels->encodeRows(rgba));
    }
    channels->setHintToolTip(tr("The channels generated. A is always generated. A layer's first four channels take "
                                "the colours' four components in order, any further channel is 0."));
    page->addKnob(channels);
    _channels = channels;

    _colorFront = createColorKnob(this, page, tr("Color Front"), kDeepConstantParamColorFront,
                                  tr("The colour of the front sample. The samples behind it are coloured linearly "
                                     "towards Color Back."),
                                  0.2);
    _colorBack = createColorKnob(this, page, tr("Color Back"), kDeepConstantParamColorBack,
                                 tr("The colour of the back sample. The samples in front of it are coloured linearly "
                                    "towards Color Front."),
                                 0.5);

    const ExtentKnobs::FormatKnobSet formatKnobs = ExtentKnobs::createFormatKnobs(this, page);
    _formatSize = formatKnobs.size;
    _formatPar = formatKnobs.par;

    KnobChoicePtr splitAlphaMode = createKnob<KnobChoice>(tr("Split Alpha Mode"));
    splitAlphaMode->setName(kDeepConstantParamSplitAlphaMode);
    splitAlphaMode->setHintToolTip(tr("How a colour is shared among the samples of a pixel."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("uniform", tr("Uniform").toStdString(),
                                       tr("Every sample has the colour as is, so the flattened pixel does not "
                                          "match it.")
                                           .toStdString()));
        options.push_back(ChoiceOption("additive", tr("Additive").toStdString(),
                                       tr("The colour divided by the number of samples, so the samples' values "
                                          "sum to it but the flattened pixel does not match it.")
                                           .toStdString()));
        options.push_back(ChoiceOption("multiplicative", tr("Multiplicative").toStdString(),
                                       tr("Each sample has the alpha that, composited over itself once per sample, "
                                          "gives the colour's alpha, so the flattened pixel matches the colour.")
                                           .toStdString()));
        splitAlphaMode->populateChoices(options);
    }
    splitAlphaMode->setDefaultValue((int)eSplitAlphaModeMultiplicative);
    page->addKnob(splitAlphaMode);
    _splitAlphaMode = splitAlphaMode;

    _front = createDepthKnob(this, page, tr("Front"), kDeepConstantParamFront,
                             tr("The depth the front sample starts at."), 0.);
    _back = createDepthKnob(this, page, tr("Back"), kDeepConstantParamBack,
                            tr("The depth the back sample ends at."), 10.);

    KnobIntPtr samples = createKnob<KnobInt>(tr("Samples"));
    samples->setName(kDeepConstantParamSamples);
    samples->setHintToolTip(tr("The number of samples in every pixel."));
    samples->setDefaultValue(1);
    samples->setMinimum(1);
    samples->setDisplayMinimum(1);
    samples->setDisplayMaximum(1000);
    samples->setAnimationEnabled(false);
    page->addKnob(samples);
    _samples = samples;

    NodePtr node = getNode();
    if (node) {
        node->declareLayerKnob(channels, -1, LayerKnobSpec::eRoleTarget);
    }
} // DeepConstant::initializeKnobs

float
DeepConstant::splitValue(float value,
                         float alpha,
                         int samples,
                         SplitAlphaModeEnum mode)
{
    const int count = std::max(1, samples);

    switch (mode) {
    case eSplitAlphaModeUniform:
        return value;
    case eSplitAlphaModeAdditive:
        return value / (float)count;
    case eSplitAlphaModeMultiplicative:
        break;
    }
    // As alpha goes to 0 the share tends to value / count, which a zero alpha takes directly.
    if (alpha <= 0.f) {
        return value / (float)count;
    }
    const double covered = std::min(1.f, alpha);
    const double share = 1. - std::pow(1. - covered, 1. / (double)count);

    return (float)((double)value / (double)alpha * share);
}

std::vector<std::pair<std::string, int>>
DeepConstant::outputChannels(double time,
                             ViewIdx view) const
{
    static const char* const kColorNames[4] = { "R", "G", "B", "A" };
    std::vector<std::pair<std::string, int>> result;
    std::set<std::string> seen;
    KnobChannelSetPtr channels = _channels.lock();
    NodePtr node = getNode();

    if (channels && node) {
        std::list<ImageLayerDesc> registryPlanes;
        node->listLayersForKnob(channels, time, view, &registryPlanes);
        const std::vector<ResolvedLayer> resolved = channels->resolve(registryPlanes);
        for (std::vector<ResolvedLayer>::const_iterator it = resolved.begin(); it != resolved.end(); ++it) {
            if (it->desc.isColorLayer()) {
                const std::bitset<4> bits = it->channels | it->zeroChannels;
                for (int b = 0; b < 4; ++b) {
                    if (bits[b] && seen.insert(kColorNames[b]).second) {
                        result.push_back(std::make_pair(std::string(kColorNames[b]), b));
                    }
                }
                continue;
            }
            for (int c = 0; c < it->desc.getNumComponents(); ++c) {
                if (!it->isChannelSelected(c)) {
                    continue;
                }
                const std::string name = DeepLayers::channelName(it->desc, c);
                if (!name.empty() && (name != "Z") && (name != "ZBack") && seen.insert(name).second) {
                    result.push_back(std::make_pair(name, (c < 4) ? c : -1));
                }
            }
        }
    }
    if (seen.find("A") == seen.end()) {
        result.push_back(std::make_pair(std::string("A"), 3));
    }

    return result;
} // DeepConstant::outputChannels

bool
DeepConstant::getFormat(double time,
                        ViewIdx view,
                        int* width,
                        int* height,
                        double* par) const
{
    KnobIntPtr size = _formatSize.lock();
    KnobDoublePtr parKnob = _formatPar.lock();

    if (!size || !parKnob) {
        return false;
    }
    *width = std::max(0, (int)size->getValueAtTime(time, 0, view));
    *height = std::max(0, (int)size->getValueAtTime(time, 1, view));
    *par = parKnob->getValueAtTime(time, 0, view);

    return true;
}

StatusEnum
DeepConstant::getRegionOfDefinition(U64 /*hash*/,
                                    double time,
                                    const RenderScale& /*scale*/,
                                    ViewIdx view,
                                    RectD* rod)
{
    int width = 0;
    int height = 0;
    double par = 1.;

    if (!getFormat(time, view, &width, &height, &par)) {
        return eStatusReplyDefault;
    }
    *rod = RectD(0., 0., width * par, height);

    return eStatusOK;
}

StatusEnum
DeepConstant::getPreferredMetadataAt(double time,
                                     ViewIdx view,
                                     NodeMetadata& metadata)
{
    int width = 0;
    int height = 0;
    double par = 1.;

    if (!getFormat(time, view, &width, &height, &par)) {
        return eStatusFailed;
    }
    metadata.setOutputFormat(RectI(0, 0, width, height));
    metadata.setPixelAspectRatio(-1, par);

    return eStatusOK;
}

void
DeepConstant::getDeepLayers(double time,
                            ViewIdx view,
                            std::list<ImageLayerDesc>* layers)
{
    const std::vector<std::pair<std::string, int>> channels = outputChannels(time, view);
    std::vector<std::string> names;

    for (std::size_t i = 0; i < channels.size(); ++i) {
        names.push_back(channels[i].first);
    }
    DeepLayers::groupDeepChannels(names, layers);
}

void
DeepConstant::onChannelsSelectorRefreshed()
{
    KnobChannelSetPtr channels = _channels.lock();
    NodePtr node = getNode();
    AppInstancePtr app = getApp();

    if (!channels || !node || !app) {
        return;
    }
    std::list<ImageLayerDesc> registryPlanes;
    node->listLayersForKnob(channels, app->getTimeLine()->currentFrame(), ViewIdx(0), &registryPlanes);
    std::string signature;
    const std::vector<ResolvedLayer> resolved = channels->resolve(registryPlanes);
    for (std::vector<ResolvedLayer>::const_iterator it = resolved.begin(); it != resolved.end(); ++it) {
        signature += it->desc.getLayerID() + ":" + it->channels.to_string() + ":" + it->zeroChannels.to_string() + ";";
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
DeepConstant::appendNodeContentHash(ContentHasher& h) const
{
    std::lock_guard<std::mutex> lock(_registrySignatureMutex);
    h.appendString(_registrySignature);
}

StatusEnum
DeepConstant::renderDeep(const DeepRenderActionArgs& args)
{
    const std::vector<std::pair<std::string, int>> channels = outputChannels(args.time, args.view);
    std::vector<std::string> channelNames;
    std::vector<int> components;
    int alphaChannelIndex = 0;

    for (std::size_t i = 0; i < channels.size(); ++i) {
        if (channels[i].first == "A") {
            alphaChannelIndex = (int)i;
        }
        channelNames.push_back(channels[i].first);
        components.push_back(channels[i].second);
    }

    KnobIntPtr samplesKnob = _samples.lock();
    const int samples = std::max(1, samplesKnob ? (int)samplesKnob->getValueAtTime(args.time, 0, args.view) : 1);
    KnobChoicePtr modeKnob = _splitAlphaMode.lock();
    const SplitAlphaModeEnum mode = (SplitAlphaModeEnum)(modeKnob ? modeKnob->getValueAtTime(args.time, 0, args.view) : (int)eSplitAlphaModeMultiplicative);
    KnobDoublePtr frontKnob = _front.lock();
    KnobDoublePtr backKnob = _back.lock();
    const double front = frontKnob ? frontKnob->getValueAtTime(args.time, 0, args.view) : 0.;
    const double back = backKnob ? backKnob->getValueAtTime(args.time, 0, args.view) : 10.;

    float frontValues[4];
    float backValues[4];
    KnobColorPtr colorFront = _colorFront.lock();
    KnobColorPtr colorBack = _colorBack.lock();
    for (int pass = 0; pass < 2; ++pass) {
        const KnobColorPtr& knob = (pass == 0) ? colorFront : colorBack;
        float color[4] = { 0.f, 0.f, 0.f, 0.f };
        for (int c = 0; (c < 4) && knob; ++c) {
            color[c] = (float)knob->getValueAtTime(args.time, c, args.view);
        }
        float* values = (pass == 0) ? frontValues : backValues;
        for (int c = 0; c < 4; ++c) {
            values[c] = splitValue(color[c], color[3], samples, mode);
        }
    }

    // One sample per step from Front to Back: the samples abut, so they are tidy unless the range
    // is reversed or several samples share one depth.
    const double step = (back - front) / (double)samples;
    std::vector<float> z(samples);
    std::vector<float> zback(samples);
    std::vector<std::vector<float>> values(channelNames.size(), std::vector<float>(samples, 0.f));
    for (int s = 0; s < samples; ++s) {
        const float zNear = (float)(front + step * s);
        const float zFar = (float)(front + step * (s + 1));
        z[s] = std::min(zNear, zFar);
        zback[s] = std::max(zNear, zFar);
        const float weight = (samples > 1) ? ((float)s / (float)(samples - 1)) : 0.f;
        for (std::size_t c = 0; c < channelNames.size(); ++c) {
            const int component = components[c];
            if (component >= 0) {
                values[c][s] = (weight * backValues[component]) + ((1.f - weight) * frontValues[component]);
            }
        }
    }
    const bool resultIsTidy = (back > front) || (samples == 1);

    clearPersistentMessage(false);

    return renderDeepTwoPass(args, channelNames, alphaChannelIndex, [samples](int, int) -> U32 { return (U32)samples; }, [&z, &zback, &values](int, int, const MutableDeepPixelView& out) {
        for (int s = 0; s < out.numSamples; ++s) {
            out.z[s] = z[s];
            out.zback[s] = zback[s];
            for (int c = 0; c < out.numChannels; ++c) {
                out.channels[c][s] = values[c][s];
            }
        } }, resultIsTidy);
} // DeepConstant::renderDeep

NATRON_NAMESPACE_EXIT
