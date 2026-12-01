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

#ifndef Engine_DeepSampleOptimizer_h
#define Engine_DeepSampleOptimizer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

NATRON_NAMESPACE_ENTER

/**
 * @brief Per-pixel deep sample thinning, free of any image type. thinSamples() runs the sample
 * thinner's passes over one pixel.
 **/
namespace DeepSampleOptimizer {

/**
 * @brief The sample thinner's controls; the defaults are the node's.
 **/
struct ThinnerSettings {
    bool depthClip = false;
    float zNear = 0.f;
    float zFar = 1e10f;
    bool cullTransparent = true;
    float alphaThreshold = 0.f;
    bool occlusionCutoff = true;
    float occlusionAlpha = 0.999f;
    bool contributionCull = true;
    float contributionMin = 0.001f;
    bool volumetricCollapse = false;
    float volumeAlphaMax = 0.01f;
    int volumeGroupSize = 4;
    bool mergeSamples = true;
    float tolerance = 0.01f;
    float colorTolerance = 0.01f;
    int maxSamples = 0;
};

/**
 * @brief One input sample as the thinner reads it: @p index is its position in the pixel,
 * @p rgb its premultiplied colour.
 **/
struct ThinnerSample {
    float zFront;
    float zBack;
    float alpha;
    float rgb[3];
    int index;
};

/**
 * @brief An output sample: the run [start, end) of the sorted samples, whose alive members
 * merge into it.
 **/
struct ThinnerGroup {
    int start;
    int end;
};

struct ThinnerScratch {
    std::vector<ThinnerSample> sorted;
    std::vector<char> alive;
    std::vector<ThinnerGroup> groups;
};

/**
 * @brief Thins the pixel whose samples the caller put in @p scratch->sorted. Sorts them by
 * front depth, then runs, in order: depth clip, alpha cull, occlusion cutoff, contribution
 * cull, volumetric collapse, merge and the cap, each dropping samples from @p scratch->alive.
 * @p scratch->groups ends up listing the output samples, nearest first; every group holds at
 * least one alive sample, and a group of one is that sample unchanged.
 **/
inline void
thinSamples(const ThinnerSettings& settings,
            ThinnerScratch* scratch)
{
    std::vector<ThinnerSample>& sorted = scratch->sorted;
    std::vector<char>& alive = scratch->alive;
    std::vector<ThinnerGroup>& groups = scratch->groups;
    const int count = (int)sorted.size();

    groups.clear();
    std::stable_sort(sorted.begin(), sorted.end(), [](const ThinnerSample& a, const ThinnerSample& b) {
        return a.zFront < b.zFront;
    });
    alive.assign(sorted.size(), 1);

    if (settings.depthClip) {
        for (int s = 0; s < count; ++s) {
            const float z = sorted[(std::size_t)s].zFront;
            if ((z < settings.zNear) || (z > settings.zFar)) {
                alive[(std::size_t)s] = 0;
            }
        }
    }

    if (settings.cullTransparent) {
        for (int s = 0; s < count; ++s) {
            if (alive[(std::size_t)s] && (sorted[(std::size_t)s].alpha <= settings.alphaThreshold)) {
                alive[(std::size_t)s] = 0;
            }
        }
    }

    if (settings.occlusionCutoff) {
        float accAlpha = 0.f;
        bool occluded = false;
        for (int s = 0; s < count; ++s) {
            if (!alive[(std::size_t)s]) {
                continue;
            }
            if (occluded) {
                alive[(std::size_t)s] = 0;
                continue;
            }
            accAlpha += sorted[(std::size_t)s].alpha * (1.f - accAlpha);
            if (accAlpha >= settings.occlusionAlpha) {
                occluded = true;
            }
        }
    }

    if (settings.contributionCull) {
        float accAlpha = 0.f;
        for (int s = 0; s < count; ++s) {
            if (!alive[(std::size_t)s]) {
                continue;
            }
            const float contribution = sorted[(std::size_t)s].alpha * (1.f - accAlpha);
            if (contribution < settings.contributionMin) {
                alive[(std::size_t)s] = 0;
                continue;
            }
            accAlpha += contribution;
        }
    }

    const int groupSize = settings.volumeGroupSize;
    if (settings.volumetricCollapse && (groupSize >= 2)) {
        int runStart = -1;
        int runLen = 0;
        // One step past the end closes a run reaching the last sample.
        for (int s = 0; s <= count; ++s) {
            const bool volumetric = (s < count) && alive[(std::size_t)s] && (sorted[(std::size_t)s].alpha < settings.volumeAlphaMax);
            if (volumetric) {
                if (runStart < 0) {
                    runStart = s;
                }
                ++runLen;
                continue;
            }
            // Widened: a group size near INT_MAX would overflow pos + groupSize.
            for (long long pos = runStart; (runStart >= 0) && ((pos + groupSize) <= ((long long)runStart + runLen)); pos += groupSize) {
                for (long long k = pos + 1; k < (pos + groupSize); ++k) {
                    alive[(std::size_t)k] = 0;
                }
            }
            runStart = -1;
            runLen = 0;
        }
    }

    if (settings.mergeSamples && (settings.tolerance > 0.f)) {
        int gs = -1;
        for (int s = 0; s < count; ++s) {
            if (!alive[(std::size_t)s]) {
                continue;
            }
            if (gs < 0) {
                gs = s;
                continue;
            }
            const ThinnerSample& start = sorted[(std::size_t)gs];
            const ThinnerSample& next = sorted[(std::size_t)s];
            const bool zClose = (next.zFront - start.zFront) <= settings.tolerance;
            bool colorClose = settings.colorTolerance <= 0.f;
            if (!colorClose) {
                float d = 0.f;
                for (int c = 0; c < 3; ++c) {
                    d = std::max(d, std::fabs(next.rgb[c] - start.rgb[c]));
                }
                colorClose = d <= settings.colorTolerance;
            }
            if (!(zClose && colorClose)) {
                groups.push_back(ThinnerGroup { gs, s });
                gs = s;
            }
        }
        if (gs >= 0) {
            groups.push_back(ThinnerGroup { gs, count });
        }
    } else {
        for (int s = 0; s < count; ++s) {
            if (alive[(std::size_t)s]) {
                groups.push_back(ThinnerGroup { s, s + 1 });
            }
        }
    }

    if ((settings.maxSamples > 0) && ((int)groups.size() > settings.maxSamples)) {
        groups.resize((std::size_t)settings.maxSamples);
    }
} // thinSamples
} // namespace DeepSampleOptimizer

NATRON_NAMESPACE_EXIT

#endif // Engine_DeepSampleOptimizer_h
