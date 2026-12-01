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

#include "DeepThinner.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include <QMetaObject>
#include <QString>

#include "Engine/AppManager.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

namespace {
KnobBoolPtr
createToggle(DeepThinner* effect,
             const KnobPagePtr& page,
             const QString& label,
             const char* name,
             bool defaultValue,
             const QString& hint)
{
    KnobBoolPtr knob = AppManager::createKnob<KnobBool>(effect, label);

    knob->setName(name);
    knob->setDefaultValue(defaultValue);
    knob->setAnimationEnabled(false);
    knob->setHintToolTip(hint);
    page->addKnob(knob);

    return knob;
}

KnobDoublePtr
createAmount(DeepThinner* effect,
             const KnobPagePtr& page,
             const QString& label,
             const char* name,
             double defaultValue,
             double displayMinimum,
             double displayMaximum,
             const QString& hint)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(effect, label);

    knob->setName(name);
    knob->setDefaultValue(defaultValue);
    knob->setDisplayMinimum(displayMinimum);
    knob->setDisplayMaximum(displayMaximum);
    knob->setHintToolTip(hint);
    page->addKnob(knob);

    return knob;
}

KnobIntPtr
createCount(DeepThinner* effect,
            const KnobPagePtr& page,
            const QString& label,
            const char* name,
            int defaultValue,
            int minimum,
            int displayMaximum,
            const QString& hint)
{
    KnobIntPtr knob = AppManager::createKnob<KnobInt>(effect, label);

    knob->setName(name);
    knob->setDefaultValue(defaultValue);
    knob->setMinimum(minimum);
    knob->setMaximum(std::numeric_limits<int>::max());
    knob->setDisplayMinimum(minimum);
    knob->setDisplayMaximum(displayMaximum);
    knob->setHintToolTip(hint);
    page->addKnob(knob);

    return knob;
}

template <typename KNOB>
void
enableKnob(const std::weak_ptr<KNOB>& knob,
           bool enabled)
{
    const std::shared_ptr<KNOB> locked = knob.lock();

    if (locked) {
        locked->setAllDimensionsEnabled(enabled);
    }
}

template <typename KNOB>
bool
isKnob(const std::weak_ptr<KNOB>& knob,
       const KnobI* k)
{
    const std::shared_ptr<KNOB> locked = knob.lock();

    return locked && (locked.get() == k);
}
} // anonymous namespace

void
DeepThinner::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _depthClip = createToggle(this, page, tr("Depth Clip"), kDeepThinnerParamDepthClip, false,
                              tr("Remove the samples whose front depth lies outside Z Near to Z Far."));
    _zNear = createAmount(this, page, tr("Z Near"), kDeepThinnerParamZNear, 0., 0., 100.,
                          tr("With Depth Clip on, samples with a front depth below this are removed."));
    _zFar = createAmount(this, page, tr("Z Far"), kDeepThinnerParamZFar, 1e10, 1., 100000.,
                         tr("With Depth Clip on, samples with a front depth above this are removed."));

    _cullTransparent = createToggle(this, page, tr("Cull Transparent"), kDeepThinnerParamCullTransparent, true,
                                    tr("Remove the samples whose alpha is at or below Alpha Threshold."));
    _alphaThreshold = createAmount(this, page, tr("Alpha Threshold"), kDeepThinnerParamAlphaThreshold, 0., 0., 0.1,
                                   tr("With Cull Transparent on, samples with alpha at or below this are removed. 0 "
                                      "removes only fully transparent samples."));

    _occlusionCutoff = createToggle(this, page, tr("Occlusion Cutoff"), kDeepThinnerParamOcclusionCutoff, true,
                                    tr("Remove every sample behind the depth where the alpha accumulated front to back "
                                       "reaches Occlusion Alpha. Usually removes the most samples."));
    _occlusionAlpha = createAmount(this, page, tr("Occlusion Alpha"), kDeepThinnerParamOcclusionAlpha, 0.999, 0.9, 1.,
                                   tr("The accumulated alpha past which Occlusion Cutoff removes the samples behind. "
                                      "0.999 removes everything behind 99.9% coverage."));

    _contributionCull = createToggle(this, page, tr("Contribution Cull"), kDeepThinnerParamContributionCull, true,
                                     tr("Remove the samples whose visible contribution, their alpha times the coverage "
                                        "the samples in front leave, is below Contribution Min."));
    _contributionMin = createAmount(this, page, tr("Contribution Min"), kDeepThinnerParamContributionMin, 0.001, 0., 0.05,
                                    tr("The visible contribution a sample needs to be kept by Contribution Cull. 0.001 "
                                       "is conservative, 0.01 aggressive."));

    _volumetricCollapse = createToggle(this, page, tr("Volumetric Collapse"), kDeepThinnerParamVolumetricCollapse, false,
                                       tr("Keep one of every Volume Group Size consecutive samples with alpha below "
                                          "Volume Alpha Max, thinning out the many faint samples of fog, smoke and "
                                          "other volumes."));
    _volumeAlphaMax = createAmount(this, page, tr("Volume Alpha Max"), kDeepThinnerParamVolumeAlphaMax, 0.01, 0., 0.1,
                                   tr("Samples with alpha below this count as volume samples for Volumetric Collapse."));
    _volumeGroupSize = createCount(this, page, tr("Volume Group Size"), kDeepThinnerParamVolumeGroupSize, 4, 2, 16,
                                   tr("How many consecutive volume samples Volumetric Collapse reduces to one. Higher "
                                      "removes more."));

    _mergeSamples = createToggle(this, page, tr("Merge Samples"), kDeepThinnerParamMergeSamples, true,
                                 tr("Merge runs of consecutive samples close in depth and in colour into one, "
                                    "composited front to back."));
    _tolerance = createAmount(this, page, tr("Tolerance"), kDeepThinnerParamTolerance, 0.01, 0., 1.,
                              tr("How far behind the front depth of a run's first sample another sample's front "
                                 "depth may lie to merge into the run. 0 merges nothing."));
    _colorTolerance = createAmount(this, page, tr("Color Tolerance"), kDeepThinnerParamColorTolerance, 0.01, 0., 0.1,
                                   tr("The largest difference in premultiplied red, green or blue from a run's first "
                                      "sample a sample may have to merge into the run. 0 merges by depth alone."));

    _maxSamples = createCount(this, page, tr("Max Samples"), kDeepThinnerParamMaxSamples, 0, 0, 256,
                              tr("Keep at most this many samples per pixel, the nearest ones. 0 keeps them all."));

    KnobStringPtr statistics = createKnob<KnobString>(tr("Statistics"));
    statistics->setName(kDeepThinnerParamStatistics);
    statistics->setHintToolTip(tr("How many samples the last rendered frame read and wrote, summed over its tiles."));
    statistics->setAsLabel();
    statistics->setAnimationEnabled(false);
    statistics->setEvaluateOnChange(false);
    statistics->setIsPersistent(false);
    statistics->setHashExempt(true);
    statistics->setDefaultValue(tr("No samples processed yet: render to see statistics.").toStdString());
    page->addKnob(statistics);
    _statistics = statistics;

    KnobButtonPtr update = createKnob<KnobButton>(tr("Update Statistics"));
    update->setName(kDeepThinnerParamUpdateStatistics);
    update->setHintToolTip(tr("Show the last rendered frame's counts in Statistics now."));
    update->setEvaluateOnChange(false);
    page->addKnob(update);
    _updateStatistics = update;

    updateEnabled();
} // DeepThinner::initializeKnobs

void
DeepThinner::onKnobsLoaded()
{
    updateEnabled();
}

void
DeepThinner::updateEnabled()
{
    const KnobBoolPtr depthClip = _depthClip.lock();
    const KnobBoolPtr cullTransparent = _cullTransparent.lock();
    const KnobBoolPtr occlusionCutoff = _occlusionCutoff.lock();
    const KnobBoolPtr contributionCull = _contributionCull.lock();
    const KnobBoolPtr volumetricCollapse = _volumetricCollapse.lock();
    const KnobBoolPtr mergeSamples = _mergeSamples.lock();

    const bool clip = depthClip && depthClip->getValue();
    enableKnob(_zNear, clip);
    enableKnob(_zFar, clip);
    enableKnob(_alphaThreshold, cullTransparent && cullTransparent->getValue());
    enableKnob(_occlusionAlpha, occlusionCutoff && occlusionCutoff->getValue());
    enableKnob(_contributionMin, contributionCull && contributionCull->getValue());
    const bool collapse = volumetricCollapse && volumetricCollapse->getValue();
    enableKnob(_volumeAlphaMax, collapse);
    enableKnob(_volumeGroupSize, collapse);
    const bool merge = mergeSamples && mergeSamples->getValue();
    enableKnob(_tolerance, merge);
    enableKnob(_colorTolerance, merge);
}

bool
DeepThinner::knobChanged(KnobI* k,
                         ValueChangedReasonEnum /*reason*/,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    if (isKnob(_updateStatistics, k)) {
        updateStatistics();

        return true;
    }
    if (isKnob(_depthClip, k) || isKnob(_cullTransparent, k) || isKnob(_occlusionCutoff, k) || isKnob(_contributionCull, k) || isKnob(_volumetricCollapse, k) || isKnob(_mergeSamples, k)) {
        updateEnabled();

        return true;
    }

    return false;
}

void
DeepThinner::updateStatistics()
{
    const KnobStringPtr statistics = _statistics.lock();

    if (!statistics) {
        return;
    }
    const long long samplesIn = lastSamplesIn();
    const long long samplesOut = lastSamplesOut();
    QString text;
    if (samplesIn > 0) {
        const double reduction = 100. * (1. - (double)samplesOut / (double)samplesIn);
        text = tr("In: %1   Out: %2   Removed: %3   (%4% reduction)")
                   .arg((qlonglong)samplesIn)
                   .arg((qlonglong)samplesOut)
                   .arg((qlonglong)(samplesIn - samplesOut))
                   .arg(reduction, 0, 'f', 1);
    } else {
        text = tr("No samples processed yet: render to see statistics.");
    }
    const std::string value = text.toStdString();
    if (statistics->getValue() != value) {
        statistics->setValue(value);
    }
}

void
DeepThinner::postStatistics(const DeepRenderActionArgs& args,
                            const RectI& window,
                            long long samplesIn,
                            long long samplesOut)
{
    const U64 hash = getRenderHash();
    {
        std::lock_guard<std::mutex> lock(_statisticsMutex);
        FrameStatistics& frame = _frameStatistics;
        if (!frame.valid || (frame.hash != hash) || (frame.time != args.time) || (frame.view != (int)args.view) || (frame.mipmapLevel != args.mipmapLevel)) {
            frame = FrameStatistics();
            frame.valid = true;
            frame.hash = hash;
            frame.time = args.time;
            frame.view = (int)args.view;
            frame.mipmapLevel = args.mipmapLevel;
        }
        // The deep cache grows a frame's bounds rather than tiling it, so a later render often
        // covers windows already counted; summing them as well would count pixels twice.
        for (const WindowStatistics& counted : frame.windows) {
            if (counted.window.contains(window)) {
                return;
            }
        }
        std::vector<WindowStatistics>::iterator kept = frame.windows.begin();
        for (std::vector<WindowStatistics>::iterator it = frame.windows.begin(); it != frame.windows.end(); ++it) {
            if (window.contains(it->window)) {
                frame.samplesIn -= it->samplesIn;
                frame.samplesOut -= it->samplesOut;
            } else {
                *kept++ = *it;
            }
        }
        frame.windows.erase(kept, frame.windows.end());
        frame.windows.push_back(WindowStatistics { window, samplesIn, samplesOut });
        frame.samplesIn += samplesIn;
        frame.samplesOut += samplesOut;
    }
    // One queued update covers any number of renders finishing before the main thread gets to
    // it, so a burst of tiles does not flood the event loop.
    if (!_statisticsQueued.exchange(true)) {
        QMetaObject::invokeMethod(this, [this]() {
            _statisticsQueued.store(false);
            updateStatistics(); }, Qt::QueuedConnection);
    }
}

DeepSampleOptimizer::ThinnerSettings
DeepThinner::settingsAt(double time) const
{
    DeepSampleOptimizer::ThinnerSettings settings;
    const auto toggle = [time](const KnobBoolWPtr& knob, bool fallback) -> bool {
        const KnobBoolPtr locked = knob.lock();

        return locked ? locked->getValueAtTime(time) : fallback;
    };
    const auto amount = [time](const KnobDoubleWPtr& knob, float fallback) -> float {
        const KnobDoublePtr locked = knob.lock();

        return locked ? knobValueAsFloat(locked->getValueAtTime(time)) : fallback;
    };
    const auto count = [time](const KnobIntWPtr& knob, int fallback) -> int {
        const KnobIntPtr locked = knob.lock();

        return locked ? locked->getValueAtTime(time) : fallback;
    };

    settings.depthClip = toggle(_depthClip, settings.depthClip);
    settings.zNear = amount(_zNear, settings.zNear);
    settings.zFar = amount(_zFar, settings.zFar);
    settings.cullTransparent = toggle(_cullTransparent, settings.cullTransparent);
    settings.alphaThreshold = amount(_alphaThreshold, settings.alphaThreshold);
    settings.occlusionCutoff = toggle(_occlusionCutoff, settings.occlusionCutoff);
    settings.occlusionAlpha = amount(_occlusionAlpha, settings.occlusionAlpha);
    settings.contributionCull = toggle(_contributionCull, settings.contributionCull);
    settings.contributionMin = amount(_contributionMin, settings.contributionMin);
    settings.volumetricCollapse = toggle(_volumetricCollapse, settings.volumetricCollapse);
    settings.volumeAlphaMax = amount(_volumeAlphaMax, settings.volumeAlphaMax);
    settings.volumeGroupSize = count(_volumeGroupSize, settings.volumeGroupSize);
    settings.mergeSamples = toggle(_mergeSamples, settings.mergeSamples);
    settings.tolerance = amount(_tolerance, settings.tolerance);
    settings.colorTolerance = amount(_colorTolerance, settings.colorTolerance);
    settings.maxSamples = count(_maxSamples, settings.maxSamples);

    return settings;
} // DeepThinner::settingsAt

StatusEnum
DeepThinner::getRegionOfDefinition(U64 /*hash*/,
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

StatusEnum
DeepThinner::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr input = getInput(0) ? args.getInputDeepImage(0) : DeepImagePtr();

    if (!input) {
        setPersistentMessage(eMessageTypeError, tr("No deep data to thin: nothing is connected to Source.").toStdString());

        return eStatusFailed;
    }
    clearPersistentMessage(false);

    if (!input->hasChannel("A")) {
        return renderDeepReshapingChannels(args, input, std::vector<std::string>(), std::vector<std::string>());
    }

    const DeepSampleOptimizer::ThinnerSettings settings = settingsAt(args.time);

    std::vector<std::string> channelNames;
    int alphaChannelIndex = 0;
    int rgbChannelIndex[3] = { -1, -1, -1 };
    static const char* const kRgbNames[3] = { "R", "G", "B" };
    for (std::map<std::string, DeepChannelBuffer>::const_iterator it = input->getChannels().begin(); it != input->getChannels().end(); ++it) {
        if ((it->first == "Z") || (it->first == "ZBack")) {
            continue;
        }
        if (it->first == "A") {
            alphaChannelIndex = (int)channelNames.size();
        }
        for (int c = 0; c < 3; ++c) {
            if (it->first == kRgbNames[c]) {
                rgbChannelIndex[c] = (int)channelNames.size();
            }
        }
        channelNames.push_back(it->first);
    }
    const DeepChannelBuffer* zBuffer = input->getChannel("Z");
    const DeepChannelBuffer* zBackBuffer = input->getChannel("ZBack");
    const float* const z = zBuffer ? zBuffer->data() : nullptr;
    const float* const zback = zBackBuffer ? zBackBuffer->data() : nullptr;
    std::vector<const float*> channels(channelNames.size());
    for (std::size_t c = 0; c < channelNames.size(); ++c) {
        const DeepChannelBuffer* buffer = input->getChannel(channelNames[c]);
        channels[c] = buffer ? buffer->data() : nullptr;
    }
    const float* const alpha = channels[(std::size_t)alphaChannelIndex];
    const float* rgb[3];
    for (int c = 0; c < 3; ++c) {
        rgb[c] = (rgbChannelIndex[c] >= 0) ? channels[(std::size_t)rgbChannelIndex[c]] : nullptr;
    }

    const RectI inputBounds = input->getBounds();
    const SampleTable& table = input->getSampleTable();
    const auto pixelIndex = [inputBounds](int x, int y) -> std::ptrdiff_t {
        if (!inputBounds.contains(x, y)) {
            return -1;
        }

        return ((std::ptrdiff_t)(y - inputBounds.y1) * (std::ptrdiff_t)inputBounds.width()) + (std::ptrdiff_t)(x - inputBounds.x1);
    };

    // Both passes thin the pixel from scratch: keeping each pixel's groups between them would
    // cost a per-pixel allocation the two-pass render exists to avoid.
    const auto thin = [pixelIndex, &table, z, zback, alpha, &rgb, &settings](int x, int y, U64* offset) -> DeepSampleOptimizer::ThinnerScratch* {
        thread_local DeepSampleOptimizer::ThinnerScratch scratch;
        scratch.sorted.clear();
        scratch.groups.clear();
        const std::ptrdiff_t index = pixelIndex(x, y);
        if (index < 0) {
            return &scratch;
        }
        const U32 count = table.getCount((std::size_t)index);
        *offset = table.getOffset((std::size_t)index);
        if (count == 0) {
            return &scratch;
        }
        scratch.sorted.resize(count);
        for (U32 s = 0; s < count; ++s) {
            const U64 source = *offset + s;
            DeepSampleOptimizer::ThinnerSample& sample = scratch.sorted[s];
            sample.zFront = z ? z[source] : 0.f;
            sample.zBack = zback ? zback[source] : sample.zFront;
            sample.alpha = alpha[source];
            for (int c = 0; c < 3; ++c) {
                sample.rgb[c] = rgb[c] ? rgb[c][source] : 0.f;
            }
            sample.index = (int)s;
        }
        DeepSampleOptimizer::thinSamples(settings, &scratch);

        return &scratch;
    };

    const auto countSamples = [thin](int x, int y) -> U32 {
        U64 offset = 0;

        return (U32)thin(x, y, &offset)->groups.size();
    };

    const auto fillSamples = [thin, &channels](int x, int y, const MutableDeepPixelView& out) {
        U64 offset = 0;
        const DeepSampleOptimizer::ThinnerScratch* scratch = thin(x, y, &offset);
        const int n = std::min(out.numSamples, (int)scratch->groups.size());
        for (int k = 0; k < n; ++k) {
            const DeepSampleOptimizer::ThinnerGroup& group = scratch->groups[(std::size_t)k];
            int aliveCount = 0;
            int firstAlive = -1;
            for (int s = group.start; s < group.end; ++s) {
                if (scratch->alive[(std::size_t)s]) {
                    if (firstAlive < 0) {
                        firstAlive = s;
                    }
                    ++aliveCount;
                }
            }
            if (aliveCount == 1) {
                const DeepSampleOptimizer::ThinnerSample& sample = scratch->sorted[(std::size_t)firstAlive];
                const U64 source = offset + (U64)sample.index;
                out.z[k] = sample.zFront;
                out.zback[k] = sample.zBack;
                for (int c = 0; c < out.numChannels; ++c) {
                    const float* const values = channels[(std::size_t)c];
                    out.channels[c][k] = values ? values[source] : 0.f;
                }
                continue;
            }

            float accAlpha = 0.f;
            float zFrontMin = std::numeric_limits<float>::max();
            float zBackMax = -std::numeric_limits<float>::max();
            for (int c = 0; c < out.numChannels; ++c) {
                out.channels[c][k] = 0.f;
            }
            for (int s = group.start; s < group.end; ++s) {
                if (!scratch->alive[(std::size_t)s]) {
                    continue;
                }
                const DeepSampleOptimizer::ThinnerSample& sample = scratch->sorted[(std::size_t)s];
                const float w = 1.f - accAlpha;
                if (w <= 0.f) {
                    break;
                }
                const U64 source = offset + (U64)sample.index;
                zFrontMin = std::min(zFrontMin, sample.zFront);
                zBackMax = std::max(zBackMax, sample.zBack);
                for (int c = 0; c < out.numChannels; ++c) {
                    const float* const values = channels[(std::size_t)c];
                    const float value = (c == out.alphaChannelIndex) ? sample.alpha : (values ? values[source] : 0.f);
                    out.channels[c][k] += value * w;
                }
                accAlpha += sample.alpha * w;
            }
            out.z[k] = zFrontMin;
            out.zback[k] = zBackMax;
        }
    };

    const StatusEnum status = renderDeepTwoPass(args, channelNames, alphaChannelIndex, countSamples, fillSamples, false);
    if ((status != eStatusOK) || !args.outputDeepImage) {
        return status;
    }

    const RectI outBounds = args.outputDeepImage->getBounds();
    long long samplesIn = 0;
    for (int y = outBounds.y1; y < outBounds.y2; ++y) {
        for (int x = outBounds.x1; x < outBounds.x2; ++x) {
            const std::ptrdiff_t index = pixelIndex(x, y);
            if (index >= 0) {
                samplesIn += (long long)table.getCount((std::size_t)index);
            }
        }
    }
    postStatistics(args, outBounds, samplesIn, (long long)args.outputDeepImage->getSampleTable().getTotalSampleCount());

    return status;
} // DeepThinner::renderDeep

NATRON_NAMESPACE_EXIT
