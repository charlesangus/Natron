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

#include "HydraDeepHost.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <unordered_map>
#include <vector>

#include "Engine/DeepPixelOps.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace HydraDeepHost {
namespace {
    const std::size_t kPixelsPerCancelCheck = 16384;
    const std::size_t kSamplesPerCancelCheck = 65536;

    bool
    cancelled(const std::atomic<bool>* cancel)
    {
        return cancel && cancel->load();
    }

    bool
    hasVolumeSample(const HydraDeepBuffer& deep,
                    int zIndex,
                    int zBackIndex)
    {
        if (zBackIndex < 0) {
            return false;
        }
        const std::vector<float>& z = deep.samples->channels[(std::size_t)zIndex];
        const std::vector<float>& zback = deep.samples->channels[(std::size_t)zBackIndex];
        const std::size_t count = std::min(z.size(), zback.size());
        for (std::size_t i = 0; i < count; ++i) {
            if (zback[i] > z[i]) {
                return true;
            }
        }

        return false;
    }

    int
    findPointAt(const DeepPixelView& view,
                int count,
                float z)
    {
        for (int s = count - 1; s >= 0; --s) {
            if ((view.z[s] == z) && view.isPointSample(s)) {
                return s;
            }
        }

        return -1;
    }

    bool
    hasCoincidentPoints(const DeepPixelView& view)
    {
        // Samples normally come sorted, where a point behind all the others needs no search.
        float farthest = -std::numeric_limits<float>::infinity();
        for (int s = 0; s < view.numSamples; ++s) {
            if (!view.isPointSample(s)) {
                continue;
            }
            if ((view.z[s] <= farthest) && (findPointAt(view, s, view.z[s]) >= 0)) {
                return true;
            }
            farthest = std::max(farthest, view.z[s]);
        }

        return false;
    }

    /**
     * Copies view into folded with the point samples at one depth put into the first of them, each over the next in
     * the order they are stored. A renderer gives each sample the alpha it has behind the ones stored before it, which
     * tidying would lose: it takes samples at one depth as unordered and blends them alike. Ids follow
     * DeepCompaction's rule, idShares holding the share of each folded sample's kept contributor.
     **/
    void
    foldCoincidentPoints(const DeepPixelView& view,
                         const bool* isId,
                         std::vector<float>* idShares,
                         DeepPixelScratch* folded)
    {
        folded->reset(view.numChannels, view.alphaChannelIndex);
        folded->setSampleCount(view.numSamples);
        if (idShares->size() < (std::size_t)view.numSamples) {
            idShares->resize((std::size_t)view.numSamples);
        }
        int kept = 0;
        for (int s = 0; s < view.numSamples; ++s) {
            const int front = view.isPointSample(s) ? findPointAt(folded->view(), kept, view.z[s]) : -1;
            const float alpha = view.channels[view.alphaChannelIndex][s];
            if (front < 0) {
                folded->z()[kept] = view.z[s];
                folded->zback()[kept] = view.zbackAt(s);
                for (int c = 0; c < view.numChannels; ++c) {
                    folded->channel(c)[kept] = view.channels[c][s];
                }
                (*idShares)[(std::size_t)kept] = alpha;
                ++kept;
                continue;
            }
            const float frontAlpha = folded->channel(view.alphaChannelIndex)[front];
            const float transmittance = 1.f - frontAlpha;
            // Bits, as for DeepCompaction: an id stored as an int's bits can read as NaN.
            bool sameIds = true;
            for (int c = 0; (c < view.numChannels) && sameIds; ++c) {
                sameIds = !isId[c] || (std::memcmp(folded->channel(c) + front, view.channels[c] + s, sizeof(float)) == 0);
            }
            const bool backCoversMore = DeepCompaction::mergeIdShares(&(*idShares)[(std::size_t)front], alpha * transmittance, sameIds);
            for (int c = 0; c < view.numChannels; ++c) {
                float& value = folded->channel(c)[front];
                if (!isId[c]) {
                    value += view.channels[c][s] * transmittance;
                } else if (backCoversMore) {
                    value = view.channels[c][s];
                }
            }
        }
        folded->setSampleCount(kept);
    }
} // anon namespace

double
numberSetting(const std::map<std::string, VtValue>& settings,
              const char* key,
              double fallback)
{
    const std::map<std::string, VtValue>::const_iterator found = settings.find(key);
    if (found == settings.end()) {
        return fallback;
    }
    const VtValue& value = found->second;
    if (value.IsHolding<float>()) {
        return value.UncheckedGet<float>();
    }
    if (value.IsHolding<double>()) {
        return value.UncheckedGet<double>();
    }
    if (value.IsHolding<int>()) {
        return value.UncheckedGet<int>();
    }

    return fallback;
}

DeepCompaction::Settings
compaction(const std::map<std::string, VtValue>& settings,
           float mergeDistance)
{
    DeepCompaction::Settings out;
    out.mergeDistance = mergeDistance;
    out.maxSamples = (int)numberSetting(settings, kHydraDeepMaxSamplesKey, out.maxSamples);
    out.alphaCull = (float)numberSetting(settings, kHydraDeepAlphaCullKey, out.alphaCull);
    out.occlusionCutoff = (float)numberSetting(settings, kHydraDeepOcclusionCutoffKey, out.occlusionCutoff);

    return out;
}

void
eraseHostSettings(std::map<std::string, VtValue>* settings)
{
    settings->erase(kHydraDeepMaxSamplesKey);
    settings->erase(kHydraDeepAlphaCullKey);
    settings->erase(kHydraDeepOcclusionCutoffKey);
}

bool
tidyAndCompact(const DeepCompaction::Settings& settings,
               const std::atomic<bool>* cancel,
               HydraDeepBuffer* deep)
{
    const int zIndex = deep->channelIndex("Z");
    const int zBackIndex = deep->channelIndex("ZBack");
    if ((zIndex < 0) || !deep->samples) {
        return true;
    }
    std::vector<int> sources;
    std::unique_ptr<bool[]> isId(new bool[deep->channelNames.size()]);
    int alphaChannelIndex = -1;
    for (std::size_t c = 0; c < deep->channelNames.size(); ++c) {
        if (((int)c == zIndex) || ((int)c == zBackIndex)) {
            continue;
        }
        if (deep->channelNames[c] == "A") {
            alphaChannelIndex = (int)sources.size();
        }
        isId[sources.size()] = DeepCompaction::isIdChannelName(deep->channelNames[c]);
        sources.push_back((int)c);
    }
    const HydraDeepSamples& in = *deep->samples;
    std::shared_ptr<HydraDeepSamples> out = std::make_shared<HydraDeepSamples>();
    const std::size_t pixels = in.sampleCounts.size();
    std::vector<const float*> pointers(sources.size());
    const auto pixelView = [&](std::size_t i) {
        const std::uint64_t offset = in.offsets[i];
        DeepPixelView view;
        view.z = in.channels[(std::size_t)zIndex].data() + offset;
        view.zback = (zBackIndex >= 0) ? in.channels[(std::size_t)zBackIndex].data() + offset : nullptr;
        for (std::size_t c = 0; c < sources.size(); ++c) {
            pointers[c] = in.channels[(std::size_t)sources[c]].data() + offset;
        }
        view.channels = pointers.data();
        view.numChannels = (int)sources.size();
        view.alphaChannelIndex = alphaChannelIndex;
        view.numSamples = (int)in.sampleCounts[i];

        return view;
    };
    if (settings.isNoOp() && !hasVolumeSample(*deep, zIndex, zBackIndex)) {
        bool coincident = false;
        for (std::size_t i = 0; (i < pixels) && !coincident && (alphaChannelIndex >= 0); ++i) {
            if (((i % kPixelsPerCancelCheck) == 0) && cancelled(cancel)) {
                return false;
            }
            coincident = hasCoincidentPoints(pixelView(i));
        }
        if (!coincident) {
            return true;
        }
    }
    out->sampleCounts.resize(pixels);
    out->offsets.resize(pixels);
    out->channels.resize(in.channels.size());
    DeepTidyWorkspace work;
    DeepPixelScratch folded;
    std::vector<float> foldShares;
    DeepPixelScratch compacted;
    std::uint64_t total = 0;
    for (std::size_t i = 0; i < pixels; ++i) {
        if (((i % kPixelsPerCancelCheck) == 0) && cancelled(cancel)) {
            return false;
        }
        DeepPixelView view = pixelView(i);
        if ((alphaChannelIndex >= 0) && hasCoincidentPoints(view)) {
            foldCoincidentPoints(view, isId.get(), &foldShares, &folded);
            view = folded.view();
        }
        const int kept = DeepCompaction::tidyAndCompactPixel(settings, view, isId.get(), &work, &compacted);
        out->sampleCounts[i] = (std::uint32_t)kept;
        out->offsets[i] = total;
        out->channels[(std::size_t)zIndex].insert(out->channels[(std::size_t)zIndex].end(), compacted.z(), compacted.z() + kept);
        if (zBackIndex >= 0) {
            out->channels[(std::size_t)zBackIndex].insert(out->channels[(std::size_t)zBackIndex].end(), compacted.zback(), compacted.zback() + kept);
        }
        for (std::size_t c = 0; c < sources.size(); ++c) {
            out->channels[(std::size_t)sources[c]].insert(out->channels[(std::size_t)sources[c]].end(), compacted.channel((int)c), compacted.channel((int)c) + kept);
        }
        total += (std::uint64_t)kept;
    }
    deep->samples = out;

    return true;
}

bool
decodeIds(const std::function<float(std::int32_t prim, std::int32_t instance)>& idOf,
          IdEncoding encoding,
          const std::atomic<bool>* cancel,
          HydraDeepBuffer* deep)
{
    const int primIndex = deep->channelIndex("primId.id");
    const int instanceIndex = deep->channelIndex("instanceId.id");
    if ((primIndex < 0) || !deep->samples) {
        return true;
    }
    const std::vector<float>& prims = deep->samples->channels[(std::size_t)primIndex];
    const std::vector<float>* instances = (instanceIndex >= 0) ? &deep->samples->channels[(std::size_t)instanceIndex] : nullptr;
    const bool bits = (encoding == IdEncoding::eInt32Bits);
    const auto indexOf = [bits](float stored) {
        std::int32_t index = 0;
        if (bits) {
            std::memcpy(&index, &stored, sizeof(index));
        } else {
            index = (std::int32_t)stored;
        }

        return index;
    };
    std::vector<float> ids(prims.size());
    std::vector<float> instanceValues((bits && instances) ? instances->size() : 0);
    std::unordered_map<std::uint64_t, float> decoded;
    for (std::size_t i = 0; i < prims.size(); ++i) {
        if (((i % kSamplesPerCancelCheck) == 0) && cancelled(cancel)) {
            return false;
        }
        const std::int32_t instance = (instances && (i < instances->size())) ? indexOf((*instances)[i]) : -1;
        if (i < instanceValues.size()) {
            instanceValues[i] = (float)instance;
        }
        const std::int32_t prim = indexOf(prims[i]);
        if (prim < 0) {
            ids[i] = 0.f;
            continue;
        }
        const std::uint64_t key = ((std::uint64_t)(std::uint32_t)prim << 32) | (std::uint64_t)(std::uint32_t)instance;
        std::unordered_map<std::uint64_t, float>::const_iterator found = decoded.find(key);
        if (found == decoded.end()) {
            found = decoded.emplace(key, idOf(prim, instance)).first;
        }
        ids[i] = found->second;
    }
    // Samples nothing else holds, such as the ones tidyAndCompact just made, take the ids in place; samples the
    // delegate's buffer still holds are copied, since it may hand them out again.
    std::shared_ptr<HydraDeepSamples> samples;
    if (deep->samples.use_count() == 1) {
        samples = std::const_pointer_cast<HydraDeepSamples>(deep->samples);
    } else {
        samples = std::make_shared<HydraDeepSamples>();
        samples->sampleCounts = deep->samples->sampleCounts;
        samples->offsets = deep->samples->offsets;
        samples->channels.resize(deep->samples->channels.size());
        for (std::size_t c = 0; c < samples->channels.size(); ++c) {
            const bool rewritten = ((int)c == primIndex) || (((int)c == instanceIndex) && !instanceValues.empty());
            if (!rewritten) {
                samples->channels[c] = deep->samples->channels[c];
            }
        }
    }
    samples->channels[(std::size_t)primIndex].swap(ids);
    if (!instanceValues.empty()) {
        samples->channels[(std::size_t)instanceIndex].swap(instanceValues);
    }
    deep->samples = samples;

    return true;
}
} // namespace HydraDeepHost

NATRON_NAMESPACE_EXIT
