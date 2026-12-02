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

#include "DeepSlice.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr float kOpenFar = 1e30f;

struct SliceRange {
    float nearZ;
    float farZ;
    float nearFade;
    float farFade;
    bool keepOutside;
    // The depths at which the weight changes slope, sorted: a volumetric sample is cut at those
    // inside it, so each piece lies within one stretch of the weight.
    float cuts[5];
    int numCuts;
};

void
initSliceRange(float nearZ,
               float farZ,
               float nearFade,
               float farFade,
               bool keepOutside,
               SliceRange* range)
{
    range->nearZ = nearZ;
    range->farZ = farZ;
    range->nearFade = nearFade;
    range->farFade = farFade;
    range->keepOutside = keepOutside;

    // Overlapping ramps make the weight peak where they cross, so that depth is a cut too.
    const float fadeSum = nearFade + farFade;
    const float crossover = (fadeSum > 0.f) ? (nearZ + nearFade * (farZ - nearZ) / fadeSum) : nearZ;
    const float candidates[5] = { nearZ, nearZ + nearFade, farZ - farFade, farZ, crossover };
    range->numCuts = 0;
    for (int i = 0; i < 5; ++i) {
        const float cut = std::min(std::max(candidates[i], nearZ), farZ);
        range->cuts[range->numCuts++] = cut;
    }
    std::sort(range->cuts, range->cuts + range->numCuts);
    range->numCuts = (int)(std::unique(range->cuts, range->cuts + range->numCuts) - range->cuts);
}

// The weight the slice gives a sample at depth z, before Keep Outside flips it.
float
insideWeight(const SliceRange& range,
             float z)
{
    // A Far at the knob default is open-ended, so it keeps infinite depths too.
    const bool farOpen = range.farZ >= kOpenFar;
    if (!(z >= range.nearZ) || (!farOpen && !(z < range.farZ))) {
        return 0.f;
    }

    float weight = 1.f;
    if (range.nearFade > 0.f) {
        weight = std::min(weight, (z - range.nearZ) / range.nearFade);
    }
    if (range.farFade > 0.f) {
        weight = std::min(weight, (range.farZ - z) / range.farFade);
    }

    return std::max(0.f, std::min(1.f, weight));
}

float
sliceWeight(const SliceRange& range,
            float z)
{
    const float inside = insideWeight(range, z);

    return range.keepOutside ? (1.f - inside) : inside;
}

float
pieceWeight(const SliceRange& range,
            float z,
            float zback)
{
    return sliceWeight(range, (zback > z) ? (0.5f * (z + zback)) : z);
}

// The cuts lying strictly inside (z, zback), as the index of the first and one past the last.
void
interiorCuts(const SliceRange& range,
             float z,
             float zback,
             int* first,
             int* last)
{
    *first = (int)(std::upper_bound(range.cuts, range.cuts + range.numCuts, z) - range.cuts);
    *last = (int)(std::lower_bound(range.cuts, range.cuts + range.numCuts, zback) - range.cuts);
    if (*last < *first) {
        *last = *first;
    }
}

DeepPixelScratch&
pieceScratch()
{
    static thread_local DeepPixelScratch scratch;

    return scratch;
}

// One input pixel's samples resolved against the output channel list.
struct SourcePixel {
    const float* z;
    const float* zback;
    const std::vector<const float*>* channels;
    U64 offset;
    U32 count;

    float zAt(U32 s) const
    {
        return z ? z[offset + s] : 0.f;
    }

    float zbackAt(U32 s) const
    {
        const float front = zAt(s);

        return zback ? zback[offset + s] : front;
    }

    float channelAt(std::size_t c,
                    U32 s) const
    {
        const float* data = (*channels)[c];

        return data ? data[offset + s] : 0.f;
    }
};

U32
slicedSampleCount(const SourcePixel& pixel,
                  const SliceRange& range)
{
    U32 kept = 0;

    for (U32 s = 0; s < pixel.count; ++s) {
        const float z = pixel.zAt(s);
        const float zback = pixel.zbackAt(s);
        if (!(zback > z)) {
            if (sliceWeight(range, z) > 0.f) {
                ++kept;
            }
            continue;
        }
        int first = 0;
        int last = 0;
        interiorCuts(range, z, zback, &first, &last);
        float pieceFront = z;
        for (int i = first; i <= last; ++i) {
            const float pieceBack = (i < last) ? range.cuts[i] : zback;
            if (pieceWeight(range, pieceFront, pieceBack) > 0.f) {
                ++kept;
            }
            pieceFront = pieceBack;
        }
    }

    return kept;
}

void
writeSlicedSamples(const SourcePixel& pixel,
                   const SliceRange& range,
                   const MutableDeepPixelView& out)
{
    const int numChannels = out.numChannels;
    int slot = 0;

    for (U32 s = 0; s < pixel.count; ++s) {
        const float z = pixel.zAt(s);
        const float zback = pixel.zbackAt(s);
        int first = 0;
        int last = 0;
        if (zback > z) {
            interiorCuts(range, z, zback, &first, &last);
        }

        DeepPixelScratch& scratch = pieceScratch();
        scratch.reset(numChannels, out.alphaChannelIndex);
        scratch.setSampleCount(last - first + 1);
        const MutableDeepPixelView pieces = scratch.view();
        pieces.z[0] = z;
        pieces.zback[0] = zback;
        for (int c = 0; c < numChannels; ++c) {
            pieces.channels[c][0] = pixel.channelAt((std::size_t)c, s);
        }
        for (int i = first; i < last; ++i) {
            const int piece = i - first;
            DeepPixelOps::splitVolumeSample(pieces, piece, range.cuts[i], pieces, piece, piece + 1);
        }

        for (int piece = 0; piece <= last - first; ++piece) {
            const float weight = pieceWeight(range, pieces.z[piece], pieces.zback[piece]);
            if (!(weight > 0.f)) {
                continue;
            }
            out.z[slot] = pieces.z[piece];
            out.zback[slot] = pieces.zback[piece];
            for (int c = 0; c < numChannels; ++c) {
                out.channels[c][slot] = (weight < 1.f) ? (pieces.channels[c][piece] * weight) : pieces.channels[c][piece];
            }
            ++slot;
        }
    }
}

} // namespace

void
DeepSlice::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobDoublePtr nearKnob = createKnob<KnobDouble>(tr("Near"));
    nearKnob->setName("near");
    nearKnob->setDefaultValue(0.);
    nearKnob->setDisplayMinimum(0.);
    nearKnob->setDisplayMaximum(100.);
    nearKnob->setHintToolTip(tr("The depth the slice starts at. A point sample exactly at Near is inside the slice."));
    page->addKnob(nearKnob);
    _near = nearKnob;

    KnobDoublePtr farKnob = createKnob<KnobDouble>(tr("Far"));
    farKnob->setName("far");
    farKnob->setDefaultValue((double)kOpenFar);
    farKnob->setDisplayMinimum(0.);
    farKnob->setDisplayMaximum(100.);
    farKnob->setHintToolTip(tr("The depth the slice ends at. A point sample exactly at Far is outside the slice. "
                               "Far at or before Near gives an empty output."));
    page->addKnob(farKnob);
    _far = farKnob;

    KnobDoublePtr nearFade = createKnob<KnobDouble>(tr("Near Fade"));
    nearFade->setName("nearFade");
    nearFade->setDefaultValue(0.);
    nearFade->setMinimum(0.);
    nearFade->setDisplayMinimum(0.);
    nearFade->setDisplayMaximum(10.);
    nearFade->setHintToolTip(tr("The depth over which the slice ramps in from 0 at Near to full strength. "
                                "0 cuts hard at Near."));
    page->addKnob(nearFade);
    _nearFade = nearFade;

    KnobDoublePtr farFade = createKnob<KnobDouble>(tr("Far Fade"));
    farFade->setName("farFade");
    farFade->setDefaultValue(0.);
    farFade->setMinimum(0.);
    farFade->setDisplayMinimum(0.);
    farFade->setDisplayMaximum(10.);
    farFade->setHintToolTip(tr("The depth over which the slice ramps out from full strength to 0 at Far. "
                               "0 cuts hard at Far."));
    page->addKnob(farFade);
    _farFade = farFade;

    KnobChoicePtr keep = createKnob<KnobChoice>(tr("Keep"));
    keep->setName("keep");
    keep->setAnimationEnabled(false);
    {
        std::vector<ChoiceOption> choices;
        choices.push_back(ChoiceOption("inside", "Inside", tr("Keep what lies between Near and Far.").toStdString()));
        choices.push_back(ChoiceOption("outside", "Outside", tr("Keep what lies in front of Near and from Far on.").toStdString()));
        keep->populateChoices(choices);
    }
    keep->setDefaultValue((int)eKeepInside);
    keep->setHintToolTip(tr("Which side of the slice to keep. Inside and Outside are complements: together they "
                            "hold the whole input."));
    page->addKnob(keep);
    _keep = keep;
}

StatusEnum
DeepSlice::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr input = getInput(0) ? args.getInputDeepImage(0) : DeepImagePtr();

    if (!input) {
        setPersistentMessage(eMessageTypeError, tr("No deep data to slice: nothing is connected to Source.").toStdString());

        return eStatusFailed;
    }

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

    const bool hasSamples = input->getSampleTable().getTotalSampleCount() > 0;
    if (alphaChannelIndex < 0) {
        if (hasSamples) {
            setPersistentMessage(eMessageTypeError, tr("Slicing needs an alpha channel on Source: a volumetric sample is split by its alpha.").toStdString());

            return eStatusFailed;
        }
        channelNames.push_back("A");
        alphaChannelIndex = (int)channelNames.size() - 1;
    }

    KnobDoublePtr nearKnob = _near.lock();
    KnobDoublePtr farKnob = _far.lock();
    KnobDoublePtr nearFadeKnob = _nearFade.lock();
    KnobDoublePtr farFadeKnob = _farFade.lock();
    KnobChoicePtr keepKnob = _keep.lock();
    const float nearZ = nearKnob ? knobValueAsFloat(nearKnob->getValueAtTime(args.time)) : 0.f;
    const float farZ = farKnob ? knobValueAsFloat(farKnob->getValueAtTime(args.time)) : kOpenFar;
    const float nearFade = nearFadeKnob ? std::max(0.f, knobValueAsFloat(nearFadeKnob->getValueAtTime(args.time))) : 0.f;
    const float farFade = farFadeKnob ? std::max(0.f, knobValueAsFloat(farFadeKnob->getValueAtTime(args.time))) : 0.f;
    const bool keepOutside = keepKnob && (keepKnob->getValue() == (int)eKeepOutside);

    if (!(nearZ < farZ)) {
        setPersistentMessage(eMessageTypeWarning, tr("Far is at or before Near: the slice is empty.").toStdString());

        return renderDeepTwoPass(args, channelNames, alphaChannelIndex, [](int, int) -> U32 { return 0; }, [](int, int, const MutableDeepPixelView&) {}, true);
    }

    SliceRange range;
    initSliceRange(nearZ, farZ, nearFade, farFade, keepOutside, &range);

    const DeepChannelBuffer* zBuffer = input->getChannel("Z");
    const DeepChannelBuffer* zBackBuffer = input->getChannel("ZBack");
    const float* const z = zBuffer ? zBuffer->data() : nullptr;
    const float* const zback = zBackBuffer ? zBackBuffer->data() : nullptr;
    std::vector<const float*> channels(channelNames.size());
    for (std::size_t c = 0; c < channelNames.size(); ++c) {
        const DeepChannelBuffer* buffer = input->getChannel(channelNames[c]);
        channels[c] = buffer ? buffer->data() : nullptr;
    }

    const RectI inputBounds = input->getBounds();
    const SampleTable& table = input->getSampleTable();

    const auto sourcePixel = [inputBounds, &table, z, zback, &channels](int x, int y) -> SourcePixel {
        SourcePixel pixel;
        pixel.z = z;
        pixel.zback = zback;
        pixel.channels = &channels;
        pixel.offset = 0;
        pixel.count = 0;
        if (inputBounds.contains(x, y)) {
            const std::size_t index = ((std::size_t)(y - inputBounds.y1) * (std::size_t)inputBounds.width()) + (std::size_t)(x - inputBounds.x1);
            pixel.offset = table.getOffset(index);
            pixel.count = table.getCount(index);
        }

        return pixel;
    };

    clearPersistentMessage(false);

    // Cutting a sample yields pieces in depth order that never overlap one another, and dropping
    // or scaling pieces cannot make two samples overlap, so the input's tidiness carries over.
    return renderDeepTwoPass(args, channelNames, alphaChannelIndex, [&sourcePixel, &range](int x, int y) -> U32 { return slicedSampleCount(sourcePixel(x, y), range); }, [&sourcePixel, &range](int x, int y, const MutableDeepPixelView& out) { writeSlicedSamples(sourcePixel(x, y), range, out); }, input->isTidy());
} // DeepSlice::renderDeep

NATRON_NAMESPACE_EXIT
