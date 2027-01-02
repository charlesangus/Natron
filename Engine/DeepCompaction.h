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

#ifndef Engine_DeepCompaction_h
#define Engine_DeepCompaction_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/DeepPixelOps.h"
#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Reduces the number of samples in a pixel's front-to-back run without changing what the
 * run flattens to, bar the two culls, which drop samples on purpose. It has no Hydra, cache or
 * EffectInstance dependency and works on DeepPixelOps' non-owning views, so a render delegate's
 * working bins, the host's buffer converter and the DeepCompact node all call the same code.
 *
 * Input contract: samples sorted front to back and non-overlapping (a tidy pixel). The result
 * is again sorted and non-overlapping. tidyAndCompactPixel() tidies a pixel first, for sources
 * such as a render delegate's that put surfaces inside volume samples.
 *
 * Stages, in order:
 *  1. Alpha cull: a sample whose alpha is below alphaCull is dropped. 0 is off.
 *  2. Occlusion cutoff: walking front to back, once the alpha accumulated by the kept samples,
 *     acc = acc + a * (1 - acc), reaches occlusionCutoff, every sample behind is dropped. A
 *     cutoff of 1 or more is off.
 *  3. Distance merge: neighbouring point samples are merged while the gap between them is at
 *     most mergeDistance. Volumetric samples are left to the budget: a run of contiguous
 *     segments (gap 0) is the depth profile of a volume, which a merge would flatten. 0 is off.
 *  4. Budget: while more than maxSamples remain, the adjacent pair with the smallest gap is
 *     merged (the frontmost pair on a tie). 0 is unlimited.
 *
 * The gap between adjacent samples A (front) and B is max(0, z(B) - zback(A)), which for point
 * samples is the difference of their depths. A distance merge keeps folding the next point
 * sample into the group while that gap, measured from the group's merged zback, stays within
 * mergeDistance, so a group of point samples spans at most mergeDistance in depth.
 *
 * Merge rule for A (front) and B (behind), the result replacing A:
 *  - every channel except alpha: c = cA + cB * (1 - aA)
 *  - alpha: a = aA + aB * (1 - aA)
 *  - z = z(A); zback = zback(B) when either sample is volumetric, otherwise z(A) (a merge of
 *    point samples stays a point sample, so it does not start to overlap its neighbours)
 *  - an id channel (see isIdChannelName()) is not summed: it takes the value of the single
 *    contributor that shows most of the pixel. Every sample starts as one contributor showing
 *    its alpha; a merged sample remembers the share its kept contributor shows, sA. B's kept
 *    contributor shows sB * (1 - aA) in the merge and takes over when that is more than sA, A on
 *    a tie; the merged sample's share is the larger of the two. Samples whose id channels all
 *    hold the same values are one contributor, whose shares add: sA + sB * (1 - aA). Without id
 *    channels nothing is tracked. mergeIdShares() is the rule, for callers that fold samples
 *    of their own. Only the kept contributor's share is remembered, so the kept id is the one
 *    that shows most among those kept so far: an id that lost a merge starts again from its
 *    next sample's share, and when it has several samples which merge into the kept one apart,
 *    the result depends on the order of the merges.
 * Channels are premultiplied by their sample's alpha, as everywhere in DeepPixelOps, so the
 * merged sample flattens exactly as the pair did. Merging never reorders samples.
 **/
namespace DeepCompaction {

struct Settings {
    float mergeDistance = 0.1f;
    int maxSamples = 0;
    float alphaCull = 0.f;
    float occlusionCutoff = 1.f;

    // True when compaction would leave every pixel untouched.
    bool isNoOp() const
    {
        return (mergeDistance <= 0.f) && (maxSamples <= 0) && (alphaCull <= 0.f) && (occlusionCutoff >= 1.f);
    }
};

/**
 * @brief Whether a deep channel is a per-sample identifier that must be kept rather than summed:
 * its last dot-separated component is "id" or "primId", compared case-insensitively.
 **/
bool isIdChannelName(const std::string& name) WARN_UNUSED_RETURN;

/**
 * @brief The id rule above. backShare is already scaled by the front's transmittance. Returns
 * true when the back's ids take over; frontShare becomes the merged sample's share.
 **/
bool mergeIdShares(float* frontShare,
                   float backShare,
                   bool sameIds) WARN_UNUSED_RETURN;

/**
 * @brief Whether sample front of frontChannels and sample back of backChannels hold the same
 * bits in every channel isIdChannel marks, of numChannels. Bits, not values, as an id stored as
 * an int's bits reads as NaN past 0x7f800000.
 **/
bool sameIds(const float* const* frontChannels,
             int front,
             const float* const* backChannels,
             int back,
             const bool* isIdChannel,
             int numChannels) WARN_UNUSED_RETURN;

/**
 * @brief Compacts the samples of pixel in place and returns how many remain; slots from the
 * returned count on are left unspecified. pixel.zback must be non-null. isIdChannel is either
 * null or has pixel.numChannels entries; pixel.alphaChannelIndex of -1 means no alpha channel,
 * which then reads as 0 everywhere: nothing is culled or occluded and merging just adds. work is
 * caller-owned and holds the id shares; it allocates only when it must grow. idShares, when not
 * null, has pixel.numSamples entries: the share each sample's kept contributor shows, in units of
 * its alpha, for samples that are already merges; otherwise every sample starts from its alpha.
 * It must not point into work.
 **/
int compactSamples(const Settings& settings,
                   const MutableDeepPixelView& pixel,
                   const bool* isIdChannel,
                   DeepTidyWorkspace* work,
                   const float* idShares = nullptr) WARN_UNUSED_RETURN;

/**
 * @brief Copies source into out (resized to hold it), compacts the copy and sets out's sample
 * count to the result, which is returned. The convenience for callers that read an immutable
 * view, such as a tidy DeepImage's channel buffers at an offset. work is as for compactSamples().
 **/
int compactPixel(const Settings& settings,
                 const DeepPixelView& source,
                 const bool* isIdChannel,
                 DeepTidyWorkspace* work,
                 DeepPixelScratch* out) WARN_UNUSED_RETURN;

/**
 * @brief Writes into out the tidy equivalent of source (DeepPixelOps::tidySamples(), which splits
 * a volumetric sample at the depths of the samples inside it), compacts it and returns how many
 * samples remain, which is also out's sample count. A source without alpha cannot be split and
 * is compacted as it is, as by compactPixel(). work is caller-owned, as for tidySamples() and
 * compactSamples().
 **/
int tidyAndCompactPixel(const Settings& settings,
                        const DeepPixelView& source,
                        const bool* isIdChannel,
                        DeepTidyWorkspace* work,
                        DeepPixelScratch* out) WARN_UNUSED_RETURN;

/**
 * @brief Compacts every pixel of src into dst, which must be a freshly built DeepImage with the
 * same bounds as src and no samples. src must be tidy. Every channel of src is carried over;
 * channels named by isIdChannelName() keep the contributor that shows most. dst is marked tidy.
 * Serial; the DeepCompact node does the same work through its parallel two-pass render.
 **/
void compactImage(const Settings& settings,
                  const DeepImage& src,
                  DeepImage* dst);

} // namespace DeepCompaction

NATRON_NAMESPACE_EXIT

#endif // Engine_DeepCompaction_h
