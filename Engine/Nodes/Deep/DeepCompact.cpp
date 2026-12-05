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

#include "DeepCompact.h"

#include <atomic>
#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <QMetaObject>
#include <QString>

#include "Engine/DeepImage.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

void
DeepCompact::initializeKnobs()
{
    const DeepCompaction::Settings defaults;
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobDoublePtr mergeDistance = createKnob<KnobDouble>(tr("Merge Distance"));
    mergeDistance->setName(kDeepCompactParamMergeDistance);
    mergeDistance->setAnimationEnabled(false);
    mergeDistance->setDefaultValue((double)defaults.mergeDistance);
    mergeDistance->setMinimum(0.);
    mergeDistance->setMaximum(1e30);
    mergeDistance->setDisplayMinimum(0.);
    mergeDistance->setDisplayMaximum(10.);
    mergeDistance->setHintToolTip(tr("Point samples whose depths are within this distance, in scene units, are merged into one. Volume samples are not merged by distance, so a volume keeps its depth profile; only Max Samples merges them. 0 turns the merge off."));
    page->addKnob(mergeDistance);
    _mergeDistance = mergeDistance;

    KnobIntPtr maxSamples = createKnob<KnobInt>(tr("Max Samples"));
    maxSamples->setName(kDeepCompactParamMaxSamples);
    maxSamples->setAnimationEnabled(false);
    maxSamples->setDefaultValue(defaults.maxSamples);
    maxSamples->setMinimum(0);
    maxSamples->setDisplayMinimum(0);
    maxSamples->setDisplayMaximum(64);
    maxSamples->setHintToolTip(tr("The most samples a pixel may keep. Over this, the two closest neighbouring samples are merged until the pixel fits. 0 means unlimited."));
    page->addKnob(maxSamples);
    _maxSamples = maxSamples;

    KnobDoublePtr alphaCull = createKnob<KnobDouble>(tr("Alpha Cull"));
    alphaCull->setName(kDeepCompactParamAlphaCull);
    alphaCull->setAnimationEnabled(false);
    alphaCull->setDefaultValue((double)defaults.alphaCull);
    alphaCull->setMinimum(0.);
    alphaCull->setMaximum(1.);
    alphaCull->setHintToolTip(tr("Samples whose alpha is below this are dropped. 0 turns the cull off."));
    page->addKnob(alphaCull);
    _alphaCull = alphaCull;

    KnobDoublePtr occlusionCutoff = createKnob<KnobDouble>(tr("Occlusion Cutoff"));
    occlusionCutoff->setName(kDeepCompactParamOcclusionCutoff);
    occlusionCutoff->setAnimationEnabled(false);
    occlusionCutoff->setDefaultValue((double)defaults.occlusionCutoff);
    occlusionCutoff->setMinimum(0.);
    occlusionCutoff->setMaximum(1.);
    occlusionCutoff->setHintToolTip(tr("Once the samples in front have accumulated this much alpha, every sample behind them is dropped. 1 turns the cutoff off."));
    page->addKnob(occlusionCutoff);
    _occlusionCutoff = occlusionCutoff;

    KnobStringPtr info = createKnob<KnobString>(tr("Info"));
    info->setName("info");
    info->setHintToolTip(tr("How many samples the last render read and kept."));
    info->setAsLabel();
    info->setIsPersistent(false);
    info->setEvaluateOnChange(false);
    page->addKnob(info);
    _info = info;
}

DeepCompaction::Settings
DeepCompact::readSettings(double time) const
{
    DeepCompaction::Settings settings;
    KnobDoublePtr mergeDistance = _mergeDistance.lock();
    KnobIntPtr maxSamples = _maxSamples.lock();
    KnobDoublePtr alphaCull = _alphaCull.lock();
    KnobDoublePtr occlusionCutoff = _occlusionCutoff.lock();

    if (mergeDistance) {
        settings.mergeDistance = knobValueAsFloat(mergeDistance->getValueAtTime(time));
    }
    if (maxSamples) {
        settings.maxSamples = maxSamples->getValueAtTime(time);
    }
    if (alphaCull) {
        settings.alphaCull = knobValueAsFloat(alphaCull->getValueAtTime(time));
    }
    if (occlusionCutoff) {
        settings.occlusionCutoff = knobValueAsFloat(occlusionCutoff->getValueAtTime(time));
    }

    return settings;
}

bool
DeepCompact::isIdentity(double time,
                        const RenderScale& /*scale*/,
                        const RectI& /*roi*/,
                        ViewIdx view,
                        double* inputTime,
                        ViewIdx* inputView,
                        int* inputNb)
{
    if (!readSettings(time).isNoOp()) {
        return false;
    }
    *inputTime = time;
    *inputNb = 0;
    *inputView = view;

    return true;
}

StatusEnum
DeepCompact::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr input = getInput(0) ? args.getInputDeepImage(0) : DeepImagePtr();

    if (!input) {
        setPersistentMessage(eMessageTypeError, tr("No deep data to compact: nothing is connected to Source.").toStdString());

        return eStatusFailed;
    }

    const DeepCompaction::Settings settings = readSettings(args.time);

    std::vector<std::string> channelNames;
    int alphaChannelIndex = -1;
    for (std::map<std::string, DeepChannelBuffer>::const_iterator it = input->getChannels().begin(); it != input->getChannels().end(); ++it) {
        if ((it->first == "Z") || (it->first == "ZBack")) {
            continue;
        }
        if (it->first == "A") {
            alphaChannelIndex = (int)channelNames.size();
        }
        channelNames.push_back(it->first);
    }
    const int numChannels = (int)channelNames.size();
    std::unique_ptr<bool[]> isId(new bool[channelNames.size() + 1]);
    std::vector<const float*> bases(channelNames.size());
    for (std::size_t c = 0; c < channelNames.size(); ++c) {
        isId[c] = DeepCompaction::isIdChannelName(channelNames[c]);
        bases[c] = input->getChannel(channelNames[c])->data();
    }

    const DeepChannelBuffer* zBuffer = input->getChannel("Z");
    const DeepChannelBuffer* zBackBuffer = input->getChannel("ZBack");
    const float* const z = zBuffer ? zBuffer->data() : nullptr;
    const float* const zback = zBackBuffer ? zBackBuffer->data() : nullptr;
    const bool inputTidy = input->isTidy();
    const RectI inputBounds = input->getBounds();
    const SampleTable& table = input->getSampleTable();

    std::atomic<U64> samplesIn(0);
    std::atomic<U64> samplesOut(0);

    // Both passes call this, so the fill pass sees exactly the pixel the count pass sized. The
    // result lives in the calling thread's scratch, which stays valid until its next call.
    const auto compactAt = [&](int x, int y, bool* ok) -> const DeepPixelScratch* {
        static thread_local DeepPixelScratch compacted;
        static thread_local DeepPixelScratch tidied;
        static thread_local DeepTidyWorkspace work;
        static thread_local std::vector<const float*> pixelChannels;

        *ok = false;
        if (!inputBounds.contains(x, y) || !z) {
            return nullptr;
        }
        const std::size_t index = (std::size_t)(y - inputBounds.y1) * (std::size_t)inputBounds.width() + (std::size_t)(x - inputBounds.x1);
        const U32 count = table.getCount(index);
        if (count == 0) {
            return nullptr;
        }
        const U64 offset = table.getOffset(index);
        pixelChannels.resize(bases.size());
        for (std::size_t c = 0; c < bases.size(); ++c) {
            pixelChannels[c] = bases[c] + offset;
        }
        DeepPixelView view;
        view.z = z + offset;
        view.zback = zback ? zback + offset : nullptr;
        view.channels = pixelChannels.data();
        view.numChannels = numChannels;
        view.alphaChannelIndex = alphaChannelIndex;
        view.numSamples = (int)count;
        if (!inputTidy) {
            DeepPixelOps::tidySamples(view, &tidied, &work);
            view = tidied.view();
        }
        DeepCompaction::compactPixel(settings, view, isId.get(), &compacted);
        *ok = true;

        return &compacted;
    };

    clearPersistentMessage(false);

    const StatusEnum status = renderDeepTwoPass(args, channelNames, (alphaChannelIndex >= 0) ? alphaChannelIndex : 0, [&](int x, int y) -> U32 {
        bool ok = false;
        const DeepPixelScratch* result = compactAt(x, y, &ok);
        if (!ok) {
            return 0;
        }
        const U32 kept = (U32)result->getSampleCount();
        const std::ptrdiff_t index = (std::ptrdiff_t)(y - inputBounds.y1) * (std::ptrdiff_t)inputBounds.width() + (std::ptrdiff_t)(x - inputBounds.x1);
        samplesIn += table.getCount((std::size_t)index);
        samplesOut += kept;

        return kept; }, [&](int x, int y, const MutableDeepPixelView& out) {
        bool ok = false;
        const DeepPixelScratch* result = compactAt(x, y, &ok);
        if (!ok) {
            return;
        }
        const int kept = result->getSampleCount();
        for (int s = 0; s < kept; ++s) {
            out.z[s] = result->z()[s];
            out.zback[s] = result->zback()[s];
            for (int c = 0; c < out.numChannels; ++c) {
                out.channels[c][s] = result->channel(c)[s];
            }
        } }, true);

    // Tiles render on several threads and a knob's value change notifies the GUI, so the update goes to the main thread.
    const KnobStringWPtr infoKnob = _info;
    if (status == eStatusOK) {
        const QString text = tr("Last render: %1 samples in, %2 out.").arg((qulonglong)samplesIn.load()).arg((qulonglong)samplesOut.load());
        QMetaObject::invokeMethod(this, [infoKnob, text]() {
            const KnobStringPtr info = infoKnob.lock();
            if (info) {
                info->setValue(text.toStdString());
            } }, Qt::QueuedConnection);
    }

    return status;
} // DeepCompact::renderDeep

NATRON_NAMESPACE_EXIT
