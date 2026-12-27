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

#include "DeepInfo.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <list>
#include <map>
#include <string>
#include <vector>

#include <QMetaObject>

#include "Engine/AppInstance.h"
#include "Engine/DeepImage.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Metadata/PassiveKnobUpdate.h"
#include "Engine/RectD.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace {
// Beyond this many entries the one recorded longest ago is dropped, so scrubbing a long sequence
// or editing upstream many times does not grow the table without bound.
const std::size_t kMaxRecordedEntries = 256;

template <typename KnobPtr>
void
setReadOnly(const KnobPtr& knob,
            const std::string& hint)
{
    knob->setAnimationEnabled(false);
    knob->setIsPersistent(false);
    knob->setEvaluateOnChange(false);
    knob->setAllDimensionsEnabled(false);
    knob->setHintToolTip(hint);
}

std::string
joinNames(const std::vector<std::string>& names)
{
    std::string text;

    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i > 0) {
            text += ", ";
        }
        text += names[i];
    }

    return text;
}
} // namespace

void
DeepInfo::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobDoublePtr minZ = createKnob<KnobDouble>(tr("Min Z"));
    minZ->setName(kDeepInfoParamMinZ);
    setReadOnly(minZ, tr("The smallest Z of any sample in the image at the current frame. 0 when the image "
                         "has no samples.")
                          .toStdString());
    page->addKnob(minZ);
    _minZ = minZ;

    KnobDoublePtr maxZBack = createKnob<KnobDouble>(tr("Max Z Back"));
    maxZBack->setName(kDeepInfoParamMaxZBack);
    setReadOnly(maxZBack, tr("The largest ZBack of any sample in the image at the current frame; a sample "
                             "with no ZBack counts at its Z. 0 when the image has no samples.")
                              .toStdString());
    page->addKnob(maxZBack);
    _maxZBack = maxZBack;

    KnobStringPtr totalSamples = createKnob<KnobString>(tr("Total Samples"));
    totalSamples->setName(kDeepInfoParamTotalSamples);
    setReadOnly(totalSamples, tr("The number of samples in the whole image at the current frame, at the finest render scale "
                                 "the node has rendered it at. A render at a reduced scale, such as in a zoomed-out "
                                 "viewer, counts the reduced image.")
                                  .toStdString());
    page->addKnob(totalSamples);
    _totalSamples = totalSamples;

    KnobIntPtr maxSamplesPerPixel = createKnob<KnobInt>(tr("Max Samples Per Pixel"));
    maxSamplesPerPixel->setName(kDeepInfoParamMaxSamplesPerPixel);
    setReadOnly(maxSamplesPerPixel, tr("The most samples any single pixel holds at the current frame, at the finest render "
                                       "scale the node has rendered it at.")
                                        .toStdString());
    page->addKnob(maxSamplesPerPixel);
    _maxSamplesPerPixel = maxSamplesPerPixel;

    KnobStringPtr layers = createKnob<KnobString>(tr("Layers"));
    layers->setName(kDeepInfoParamLayers);
    setReadOnly(layers, tr("The layers the Source presents.").toStdString());
    page->addKnob(layers);
    _layers = layers;

    KnobStringPtr channels = createKnob<KnobString>(tr("Channels"));
    channels->setName(kDeepInfoParamChannels);
    setReadOnly(channels, tr("The channels the Source's samples hold, Z and ZBack included.").toStdString());
    page->addKnob(channels);
    _channels = channels;
}

StatusEnum
DeepInfo::getRegionOfDefinition(U64 /*hash*/,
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

void
DeepInfo::getRegionsOfInterest(double time,
                               const RenderScale& scale,
                               const RectD& outputRoD,
                               const RectD& renderWindow,
                               ViewIdx view,
                               RoIMap* ret)
{
    EffectInstance::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    EffectInstancePtr input = getInput(0);
    if (!input) {
        return;
    }
    RectD inputRod;
    bool isProjectFormat = false;
    if (input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, &inputRod, &isProjectFormat) != eStatusFailed) {
        (*ret)[input] = inputRod;
    }
}

DeepInfo::Stats
DeepInfo::computeStats(const DeepImage& image)
{
    Stats stats;
    const SampleTable& table = image.getSampleTable();

    stats.totalSamples = table.getTotalSampleCount();
    const std::vector<U32>& counts = table.getCounts();
    for (std::size_t i = 0; i < counts.size(); ++i) {
        stats.maxSamplesPerPixel = std::max(stats.maxSamplesPerPixel, counts[i]);
    }

    std::vector<std::string> names;
    for (std::map<std::string, DeepChannelBuffer>::const_iterator it = image.getChannels().begin(); it != image.getChannels().end(); ++it) {
        names.push_back(it->first);
    }
    stats.channels = joinNames(names);

    const DeepChannelBuffer* zBuffer = image.getChannel("Z");
    const DeepChannelBuffer* zBackBuffer = image.getChannel("ZBack");
    const float* const z = zBuffer ? zBuffer->data() : nullptr;
    const float* const zback = zBackBuffer ? zBackBuffer->data() : nullptr;
    const std::size_t count = (std::size_t)stats.totalSamples;
    bool seenFront = false;
    bool seenBack = false;
    for (std::size_t i = 0; i < count; ++i) {
        if (z && (i < zBuffer->size()) && std::isfinite(z[i])) {
            if (!seenFront || (z[i] < stats.minZ)) {
                stats.minZ = z[i];
                seenFront = true;
            }
        }
        // A point sample has no usable back depth of its own and counts at its Z.
        float back = 0.f;
        bool haveBack = false;
        if (zback && (i < zBackBuffer->size()) && std::isfinite(zback[i]) && (!z || (zback[i] >= z[i]))) {
            back = zback[i];
            haveBack = true;
        } else if (z && (i < zBuffer->size()) && std::isfinite(z[i])) {
            back = z[i];
            haveBack = true;
        }
        if (haveBack && (!seenBack || (back > stats.maxZBack))) {
            stats.maxZBack = back;
            seenBack = true;
        }
    }

    return stats;
}

void
DeepInfo::recordStats(U64 hash,
                      double time,
                      unsigned int mipmapLevel,
                      int view,
                      const Stats& stats)
{
    {
        std::lock_guard<std::mutex> lock(_statsMutex);
        const StatsKey key(hash, time);
        std::map<StatsKey, Recorded>::iterator found = _recorded.find(key);
        if (found != _recorded.end()) {
            const Recorded& old = found->second;
            const bool finer = mipmapLevel < old.mipmapLevel;
            const bool sameScalePreferredView = (mipmapLevel == old.mipmapLevel) && ((view == 0) || (old.view != 0));
            if (!finer && !sameScalePreferredView) {
                return;
            }
        } else if (_recorded.size() >= kMaxRecordedEntries) {
            std::map<StatsKey, Recorded>::iterator oldest = _recorded.begin();
            for (std::map<StatsKey, Recorded>::iterator it = _recorded.begin(); it != _recorded.end(); ++it) {
                if (it->second.sequence < oldest->second.sequence) {
                    oldest = it;
                }
            }
            _recorded.erase(oldest);
        }
        Recorded& entry = _recorded[key];
        entry.stats = stats;
        entry.mipmapLevel = mipmapLevel;
        entry.view = view;
        entry.sequence = ++_recordSequence;
    }

    scheduleRefresh();
}

void
DeepInfo::scheduleRefresh()
{
    if (_refreshPending.exchange(true)) {
        return;
    }
    QMetaObject::invokeMethod(this, [this]() {
        _refreshPending = false;
        AppInstancePtr app = getApp();
        if (app) {
            refreshStatsDisplay(app->getTimeLine()->currentFrame());
        } }, Qt::QueuedConnection);
}

void
DeepInfo::refreshStatsDisplay(double time)
{
    Stats stats;
    {
        const StatsKey key(getHash(), time);
        std::lock_guard<std::mutex> lock(_statsMutex);
        const std::map<StatsKey, Recorded>::iterator found = _recorded.find(key);
        if (found != _recorded.end()) {
            stats = found->second.stats;
            // A cache hit does not re-run renderDeep, so eviction must spare what is still shown.
            found->second.sequence = ++_recordSequence;
        }
    }

    std::vector<std::string> layerNames;
    if (getInput(0)) {
        std::list<ImageLayerDesc> present;
        getPresentLayers(time, ViewIdx(0), 0, &present);
        for (std::list<ImageLayerDesc>::const_iterator it = present.begin(); it != present.end(); ++it) {
            layerNames.push_back(it->getLayerID());
        }
    }

    KnobDoublePtr minZ = _minZ.lock();
    if (minZ && (minZ->getValue() != (double)stats.minZ)) {
        PassiveKnobUpdate passive(this, minZ);
        minZ->setValue((double)stats.minZ);
    }
    KnobDoublePtr maxZBack = _maxZBack.lock();
    if (maxZBack && (maxZBack->getValue() != (double)stats.maxZBack)) {
        PassiveKnobUpdate passive(this, maxZBack);
        maxZBack->setValue((double)stats.maxZBack);
    }
    KnobStringPtr totalSamples = _totalSamples.lock();
    const std::string total = std::to_string((unsigned long long)stats.totalSamples);
    if (totalSamples && (totalSamples->getValue() != total)) {
        PassiveKnobUpdate passive(this, totalSamples);
        totalSamples->setValue(total);
    }
    KnobIntPtr maxSamplesPerPixel = _maxSamplesPerPixel.lock();
    if (maxSamplesPerPixel && (maxSamplesPerPixel->getValue() != (int)stats.maxSamplesPerPixel)) {
        PassiveKnobUpdate passive(this, maxSamplesPerPixel);
        maxSamplesPerPixel->setValue((int)stats.maxSamplesPerPixel);
    }
    KnobStringPtr layers = _layers.lock();
    const std::string layersText = joinNames(layerNames);
    if (layers && (layers->getValue() != layersText)) {
        PassiveKnobUpdate passive(this, layers);
        layers->setValue(layersText);
    }
    KnobStringPtr channels = _channels.lock();
    if (channels && (channels->getValue() != stats.channels)) {
        PassiveKnobUpdate passive(this, channels);
        channels->setValue(stats.channels);
    }
}

StatusEnum
DeepInfo::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr input = getInput(0) ? args.getInputDeepImage(0) : DeepImagePtr();

    if (!input) {
        setPersistentMessage(eMessageTypeError, tr("No deep data to report on: nothing is connected to Source.").toStdString());

        return eStatusFailed;
    }

    // The display looks stats up by the plain graph's hash, which a render under a non-empty
    // context would otherwise overwrite with another image's numbers.
    const U64 contextFreeHash = getContextFreeRenderHash();
    if (getRenderHash() == contextFreeHash) {
        recordStats(contextFreeHash, args.time, args.mipmapLevel, (int)args.view, computeStats(*input));
    }

    clearPersistentMessage(false);

    return renderDeepReshapingChannels(args, input, std::vector<std::string>(), std::vector<std::string>());
}

void
DeepInfo::refreshExtraStateAfterTimeChanged(bool isPlayback,
                                            double time)
{
    NativeEffectBase::refreshExtraStateAfterTimeChanged(isPlayback, time);
    refreshStatsDisplay(time);
}

void
DeepInfo::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    scheduleRefresh();
}

NATRON_NAMESPACE_EXIT
