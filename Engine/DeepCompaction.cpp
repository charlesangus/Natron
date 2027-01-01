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

#include "DeepCompaction.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <map>
#include <memory>

#include "Engine/DeepImage.h"

NATRON_NAMESPACE_ENTER

namespace DeepCompaction {

namespace {

    inline float
    alphaOf(const MutableDeepPixelView& pixel,
            int s)
    {
        return (pixel.alphaChannelIndex >= 0) ? pixel.channels[pixel.alphaChannelIndex][s] : 0.f;
    }

    inline void
    moveSample(const MutableDeepPixelView& pixel,
               float* idShares,
               int from,
               int to)
    {
        if (from == to) {
            return;
        }
        pixel.z[to] = pixel.z[from];
        pixel.zback[to] = pixel.zback[from];
        for (int c = 0; c < pixel.numChannels; ++c) {
            pixel.channels[c][to] = pixel.channels[c][from];
        }
        if (idShares) {
            idShares[to] = idShares[from];
        }
    }

    // Compares bits, as ids may be stored as the bits of an int, which read as NaN past 0x7f800000.
    bool
    sameIds(const MutableDeepPixelView& pixel,
            const bool* isIdChannel,
            int front,
            int back)
    {
        for (int c = 0; c < pixel.numChannels; ++c) {
            if (isIdChannel[c] && (std::memcmp(pixel.channels[c] + front, pixel.channels[c] + back, sizeof(float)) != 0)) {
                return false;
            }
        }

        return true;
    }

    inline bool
    isPoint(const MutableDeepPixelView& pixel,
            int s)
    {
        return pixel.zback[s] <= pixel.z[s];
    }

    inline float
    gapBetween(const MutableDeepPixelView& pixel,
               int front,
               int back)
    {
        return std::max(0.f, pixel.z[back] - pixel.zback[front]);
    }

    // Folds sample back into sample front, the rule documented in DeepCompaction.h. The caller
    // guarantees back > front. idShares is null when the pixel has no id channel.
    void
    mergePair(const MutableDeepPixelView& pixel,
              const bool* isIdChannel,
              float* idShares,
              int front,
              int back)
    {
        const float aFront = alphaOf(pixel, front);
        const float aBack = alphaOf(pixel, back);
        const float transmittance = 1.f - aFront;
        const bool backWinsId = idShares && mergeIdShares(&idShares[front], idShares[back] * transmittance, sameIds(pixel, isIdChannel, front, back));
        const bool bothPoints = isPoint(pixel, front) && isPoint(pixel, back);

        for (int c = 0; c < pixel.numChannels; ++c) {
            float* values = pixel.channels[c];
            if (c == pixel.alphaChannelIndex) {
                values[front] = aFront + aBack * transmittance;
            } else if (isIdChannel && isIdChannel[c]) {
                if (backWinsId) {
                    values[front] = values[back];
                }
            } else {
                values[front] = values[front] + values[back] * transmittance;
            }
        }
        if (!bothPoints) {
            pixel.zback[front] = pixel.zback[back];
        }
    }

} // namespace

bool
mergeIdShares(float* frontShare,
              float backShare,
              bool sameIds)
{
    const bool backWins = backShare > *frontShare;

    if (sameIds) {
        *frontShare += backShare;
    } else if (backWins) {
        *frontShare = backShare;
    }

    return backWins;
}

bool
isIdChannelName(const std::string& name)
{
    const std::string::size_type dot = name.rfind('.');
    const std::string last = (dot == std::string::npos) ? name : name.substr(dot + 1);
    std::string lower(last.size(), '\0');

    for (std::size_t i = 0; i < last.size(); ++i) {
        lower[i] = (char)std::tolower((unsigned char)last[i]);
    }

    return (lower == "id") || (lower == "primid");
}

int
compactSamples(const Settings& settings,
               const MutableDeepPixelView& pixel,
               const bool* isIdChannel,
               DeepTidyWorkspace* work)
{
    int count = pixel.numSamples;

    if (count <= 0) {
        return 0;
    }

    bool hasIds = false;
    for (int c = 0; isIdChannel && (c < pixel.numChannels); ++c) {
        hasIds = hasIds || isIdChannel[c];
    }
    float* idShares = nullptr;
    if (hasIds && ((settings.mergeDistance > 0.f) || (settings.maxSamples > 0))) {
        if (work->idShares.size() < (std::size_t)count) {
            work->idShares.resize((std::size_t)count);
        }
        idShares = work->idShares.data();
        for (int s = 0; s < count; ++s) {
            idShares[s] = alphaOf(pixel, s);
        }
    }

    const bool cull = settings.alphaCull > 0.f;
    const bool occlude = settings.occlusionCutoff < 1.f;
    if (cull || occlude) {
        int kept = 0;
        float accumulated = 0.f;
        for (int s = 0; s < count; ++s) {
            const float a = alphaOf(pixel, s);
            if (cull && (a < settings.alphaCull)) {
                continue;
            }
            if (occlude && (accumulated >= settings.occlusionCutoff)) {
                break;
            }
            moveSample(pixel, idShares, s, kept);
            ++kept;
            accumulated += a * (1.f - accumulated);
        }
        count = kept;
    }

    if ((settings.mergeDistance > 0.f) && (count > 1)) {
        int kept = 1;
        for (int s = 1; s < count; ++s) {
            if (isPoint(pixel, kept - 1) && isPoint(pixel, s) && (gapBetween(pixel, kept - 1, s) <= settings.mergeDistance)) {
                mergePair(pixel, isIdChannel, idShares, kept - 1, s);
            } else {
                moveSample(pixel, idShares, s, kept);
                ++kept;
            }
        }
        count = kept;
    }

    if (settings.maxSamples > 0) {
        while (count > settings.maxSamples) {
            int closest = 0;
            float closestGap = gapBetween(pixel, 0, 1);
            for (int i = 1; i + 1 < count; ++i) {
                const float gap = gapBetween(pixel, i, i + 1);
                if (gap < closestGap) {
                    closestGap = gap;
                    closest = i;
                }
            }
            mergePair(pixel, isIdChannel, idShares, closest, closest + 1);
            const int tail = count - (closest + 2);
            if (tail > 0) {
                if (idShares) {
                    std::memmove(idShares + closest + 1, idShares + closest + 2, (std::size_t)tail * sizeof(float));
                }
                std::memmove(pixel.z + closest + 1, pixel.z + closest + 2, (std::size_t)tail * sizeof(float));
                std::memmove(pixel.zback + closest + 1, pixel.zback + closest + 2, (std::size_t)tail * sizeof(float));
                for (int c = 0; c < pixel.numChannels; ++c) {
                    std::memmove(pixel.channels[c] + closest + 1, pixel.channels[c] + closest + 2, (std::size_t)tail * sizeof(float));
                }
            }
            --count;
        }
    }

    return count;
} // compactSamples

int
compactPixel(const Settings& settings,
             const DeepPixelView& source,
             const bool* isIdChannel,
             DeepTidyWorkspace* work,
             DeepPixelScratch* out)
{
    out->reset(source.numChannels, source.alphaChannelIndex);
    out->setSampleCount(source.numSamples);
    if (source.numSamples <= 0) {
        return 0;
    }

    const std::size_t bytes = (std::size_t)source.numSamples * sizeof(float);
    std::memcpy(out->z(), source.z, bytes);
    for (int s = 0; s < source.numSamples; ++s) {
        out->zback()[s] = source.zbackAt(s);
    }
    for (int c = 0; c < source.numChannels; ++c) {
        std::memcpy(out->channel(c), source.channels[c], bytes);
    }

    const int count = compactSamples(settings, out->view(), isIdChannel, work);
    out->setSampleCount(count);

    return count;
}

int
tidyAndCompactPixel(const Settings& settings,
                    const DeepPixelView& source,
                    const bool* isIdChannel,
                    DeepTidyWorkspace* work,
                    DeepPixelScratch* out)
{
    if (source.alphaChannelIndex < 0) {
        return compactPixel(settings, source, isIdChannel, work, out);
    }
    DeepPixelOps::tidySamples(source, out, work);
    const int count = compactSamples(settings, out->view(), isIdChannel, work);
    out->setSampleCount(count);

    return count;
}

void
compactImage(const Settings& settings,
             const DeepImage& src,
             DeepImage* dst)
{
    std::vector<std::string> names;
    int alphaIndex = -1;
    for (std::map<std::string, DeepChannelBuffer>::const_iterator it = src.getChannels().begin(); it != src.getChannels().end(); ++it) {
        if ((it->first == "Z") || (it->first == "ZBack")) {
            continue;
        }
        if (it->first == "A") {
            alphaIndex = (int)names.size();
        }
        names.push_back(it->first);
    }
    const int numChannels = (int)names.size();
    std::unique_ptr<bool[]> ids(new bool[names.size() + 1]);
    for (std::size_t c = 0; c < names.size(); ++c) {
        ids[c] = isIdChannelName(names[c]);
    }

    const SampleTable& table = src.getSampleTable();
    const std::size_t pixelCount = table.getPixelCount();
    const DeepChannelBuffer* zBuffer = src.getChannel("Z");
    const DeepChannelBuffer* zBackBuffer = src.getChannel("ZBack");
    std::vector<const float*> inBases(names.size());
    for (std::size_t c = 0; c < names.size(); ++c) {
        inBases[c] = src.getChannel(names[c])->data();
    }

    SampleTable& dstTable = dst->getSampleTableForWriting();
    DeepPixelScratch scratch;
    DeepTidyWorkspace work;
    std::vector<const float*> pixelChannels(names.size());

    // The two passes run the same deterministic compaction: the first only to learn each
    // pixel's count, the second to write survivors into buffers sized from those counts.
    const auto compactAt = [&](std::size_t index) -> int {
        const U32 count = table.getCount(index);
        if (!zBuffer || (count == 0)) {
            return 0;
        }
        const U64 offset = table.getOffset(index);
        DeepPixelView view;
        view.z = zBuffer->data() + offset;
        view.zback = zBackBuffer ? zBackBuffer->data() + offset : nullptr;
        for (int c = 0; c < numChannels; ++c) {
            pixelChannels[c] = inBases[c] + offset;
        }
        view.channels = pixelChannels.data();
        view.numChannels = numChannels;
        view.alphaChannelIndex = alphaIndex;
        view.numSamples = (int)count;

        return compactPixel(settings, view, ids.get(), &work, &scratch);
    };

    for (std::size_t index = 0; index < pixelCount; ++index) {
        dstTable.setCount(index, (U32)compactAt(index));
    }
    dstTable.recomputeOffsets();

    float* outZ = dst->getChannelForWriting("Z").dataForWriting();
    float* outZBack = dst->getChannelForWriting("ZBack").dataForWriting();
    std::vector<float*> outChannels(names.size());
    for (std::size_t c = 0; c < names.size(); ++c) {
        outChannels[c] = dst->getChannelForWriting(names[c]).dataForWriting();
    }
    for (std::size_t index = 0; index < pixelCount; ++index) {
        const int count = compactAt(index);
        const U64 offset = dstTable.getOffset(index);
        for (int s = 0; s < count; ++s) {
            outZ[offset + s] = scratch.z()[s];
            outZBack[offset + s] = scratch.zback()[s];
            for (int c = 0; c < numChannels; ++c) {
                outChannels[c][offset + s] = scratch.channel(c)[s];
            }
        }
    }
    dst->setTidy(true);
}

} // namespace DeepCompaction

NATRON_NAMESPACE_EXIT
