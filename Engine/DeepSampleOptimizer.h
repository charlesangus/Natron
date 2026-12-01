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
 * @brief Per-pixel deep sample reduction over arbitrary channel sets, free of any image type so
 * that filters gathering samples from many pixels and nodes thinning one pixel share it.
 *
 * tidyOverlapping() splits overlapping depth intervals until every interval is disjoint from or
 * identical to every other, then merges the coincident ones. optimizeSamples() groups samples
 * within a depth and colour tolerance, merges each group front to back with over, and caps the
 * count. thinSamples() runs the sample thinner's passes over one pixel.
 **/
namespace DeepSampleOptimizer {
struct SampleRecord {
    float zFront;
    float zBack;
    float alpha;
    std::vector<float> channels;
};

/**
 * @brief The largest absolute difference over the first three channels, unpremultiplied by
 * each sample's alpha. A sample with almost no alpha matches anything.
 **/
inline float
colorDistance(const std::vector<float>& a,
              float alphaA,
              const std::vector<float>& b,
              float alphaB)
{
    if ((alphaA < 1e-6f) || (alphaB < 1e-6f)) {
        return 0.f;
    }
    const float invA = 1.f / alphaA;
    const float invB = 1.f / alphaB;
    const std::size_t n = std::min<std::size_t>(3, std::min(a.size(), b.size()));
    float d = 0.f;
    for (std::size_t i = 0; i < n; ++i) {
        d = std::max(d, std::fabs(a[i] * invA - b[i] * invB));
    }

    return d;
}

namespace detail {
    /**
     * @brief Cuts @p cur at depth @p z, keeping the front piece in @p cur and writing the back one
     * to @p back. The alpha splits by optical depth, u = -ln(1 - a) shared in proportion to each
     * piece's length, so the two pieces composite back to the original; the channels scale by each
     * piece's share of the alpha.
     **/
    inline void
    splitSpan(SampleRecord& cur,
              float z,
              SampleRecord& back)
    {
        const double totalRange = (double)cur.zBack - (double)cur.zFront;
        const double ratio = ((double)z - (double)cur.zFront) / totalRange;
        const double a = (cur.alpha < 0.f) ? 0. : (cur.alpha > 1.f) ? 1.
                                                                    : (double)cur.alpha;
        double alphaFront, alphaBack, scaleFront, scaleBack;

        if (a >= 1.) {
            alphaFront = alphaBack = 1.;
            scaleFront = scaleBack = 1.;
        } else if (a <= 0.) {
            alphaFront = alphaBack = 0.;
            scaleFront = ratio;
            scaleBack = 1. - ratio;
        } else {
            const double u = -std::log1p(-a);
            alphaFront = -std::expm1(-u * ratio);
            alphaBack = -std::expm1(-u * (1. - ratio));
            scaleFront = alphaFront / a;
            scaleBack = alphaBack / a;
        }

        back.zFront = z;
        back.zBack = cur.zBack;
        back.alpha = (float)alphaBack;
        back.channels.resize(cur.channels.size());
        for (std::size_t c = 0; c < cur.channels.size(); ++c) {
            back.channels[c] = cur.channels[c] * (float)scaleBack;
            cur.channels[c] = cur.channels[c] * (float)scaleFront;
        }
        cur.zBack = z;
        cur.alpha = (float)alphaFront;
    }

    inline bool
    frontThenBack(const SampleRecord& a,
                  const SampleRecord& b)
    {
        return (a.zFront != b.zFront) ? (a.zFront < b.zFront) : (a.zBack < b.zBack);
    }
} // namespace detail

/**
 * @brief Splits overlapping volumetric samples so that every interval is disjoint from or
 * identical to every other, then merges the samples sharing an interval: volumes by the
 * mixture rule, optical depths and emissions adding, which is order-independent; points by
 * front-to-back over. The output is sorted by front, then back depth.
 **/
inline void
tidyOverlapping(std::vector<SampleRecord>& samples)
{
    if (samples.size() < 2) {
        return;
    }
    std::sort(samples.begin(), samples.end(), detail::frontThenBack);

    // One front-to-back sweep. The group is every record whose front is the smallest depth f
    // still unemitted. Round 1 cuts every member reaching past bmin, the group's nearest back,
    // at bmin; round 2 cuts at fnext, the next front, when bmin still reaches past it. The
    // rounds are ordered: cutting at bmin first fixes the cut chain, and so every piece's float
    // rounding, even when fnext is nearer. Every cut point is an existing endpoint and f only
    // grows, so the sweep visits each distinct endpoint once; splitting a pair at a time and
    // re-sorting measured near O(n^3.7) on mutually overlapping spans.
    std::vector<SampleRecord> out;
    out.reserve(samples.size() + 4);

    // The far pieces cuts leave wait here until the sweep reaches their front. pool is
    // append-only so indices into it stay valid; heap orders them by front, ties by index so a
    // group sees them in the order they were cut. A sorted vector's linear inserts would bring
    // the sweep back to O(n^3), the queue reaching O(n^2) entries.
    std::vector<SampleRecord> pool;
    std::vector<std::size_t> heap;
    const auto later = [&pool](std::size_t a, std::size_t b) {
        return (pool[a].zFront != pool[b].zFront) ? (pool[a].zFront > pool[b].zFront) : (a > b);
    };
    const auto queueSplit = [&](SampleRecord& src, float z) {
        pool.emplace_back();
        detail::splitSpan(src, z, pool.back());
        heap.push_back(pool.size() - 1);
        std::push_heap(heap.begin(), heap.end(), later);
    };

    std::size_t oi = 0;
    while ((oi < samples.size()) || !heap.empty()) {
        if (heap.empty()) {
            pool.clear();
        }

        float f;
        if (oi >= samples.size()) {
            f = pool[heap.front()].zFront;
        } else if (heap.empty()) {
            f = samples[oi].zFront;
        } else {
            f = std::min(samples[oi].zFront, pool[heap.front()].zFront);
        }

        const std::size_t gStart = out.size();
        while ((oi < samples.size()) && (samples[oi].zFront == f)) {
            out.push_back(std::move(samples[oi++]));
        }
        while (!heap.empty() && (pool[heap.front()].zFront == f)) {
            std::pop_heap(heap.begin(), heap.end(), later);
            out.push_back(std::move(pool[heap.back()]));
            heap.pop_back();
        }

        if (out.size() == gStart) {
            // A NaN depth compares false against everything, so nothing matched f; consuming
            // one record anyway keeps the sweep from stalling.
            if (oi < samples.size()) {
                out.push_back(std::move(samples[oi++]));
            } else {
                std::pop_heap(heap.begin(), heap.end(), later);
                out.push_back(std::move(pool[heap.back()]));
                heap.pop_back();
            }
            continue;
        }

        bool anyLong = false;
        float bmin = 0.f;
        for (std::size_t k = gStart; k < out.size(); ++k) {
            if (out[k].zBack > f) {
                if (!anyLong || (out[k].zBack < bmin)) {
                    bmin = out[k].zBack;
                }
                anyLong = true;
            }
        }
        // Points and inverted spans are never split.
        if (!anyLong) {
            continue;
        }

        for (std::size_t k = gStart; k < out.size(); ++k) {
            if (out[k].zBack > bmin) {
                queueSplit(out[k], bmin);
            }
        }

        float fnext;
        if ((oi >= samples.size()) && heap.empty()) {
            continue;
        } else if (oi >= samples.size()) {
            fnext = pool[heap.front()].zFront;
        } else if (heap.empty()) {
            fnext = samples[oi].zFront;
        } else {
            fnext = std::min(samples[oi].zFront, pool[heap.front()].zFront);
        }

        if (bmin > fnext) {
            for (std::size_t k = gStart; k < out.size(); ++k) {
                if (out[k].zBack > fnext) {
                    queueSplit(out[k], fnext);
                }
            }
        }
    }

    samples.swap(out);

    // The sweep already emits in this order; the sort is for coincident samples, whose order
    // over depends on. It is unstable, so coincident points or inverted spans holding different
    // surfaces may composite in either order; volumes merge order-independently.
    std::sort(samples.begin(), samples.end(), detail::frontThenBack);

    std::vector<SampleRecord>& result = out;
    result.clear();
    result.reserve(samples.size());

    std::vector<double> acc;

    std::size_t i = 0;
    while (i < samples.size()) {
        std::size_t j = i + 1;
        while ((j < samples.size()) && (samples[j].zFront == samples[i].zFront) && (samples[j].zBack == samples[i].zBack)) {
            ++j;
        }

        if ((j - i) == 1) {
            result.push_back(std::move(samples[i]));
            i = j;
            continue;
        }

        const std::size_t nChan = samples[i].channels.size();
        SampleRecord merged;
        merged.zFront = samples[i].zFront;
        merged.zBack = samples[i].zBack;
        merged.alpha = 0.f;
        merged.channels.assign(nChan, 0.f);

        if (samples[i].zBack > samples[i].zFront) {
            // Co-located media: neither is in front, so over would bias toward whichever the
            // sort placed first. Optical depths u_s = -ln(1 - a_s) add, alpha = 1 - e^-u, and
            // C = (sum C_s u_s / a_s) alpha / u, from the transfer equation over the mixture.
            double u = 0.;
            int opaque = 0;
            acc.assign(nChan, 0.);
            for (std::size_t s = i; s < j; ++s) {
                const double a = (samples[s].alpha < 0.f) ? 0. : (samples[s].alpha > 1.f) ? 1.
                                                                                          : (double)samples[s].alpha;
                const std::size_t nc = std::min(nChan, samples[s].channels.size());
                if (a >= 1.) {
                    ++opaque;
                    continue;
                }
                const double us = -std::log1p(-a);
                const double v = (a > 0.) ? (us / a) : 1.;
                u += us;
                for (std::size_t c = 0; c < nc; ++c) {
                    acc[c] += (double)samples[s].channels[c] * v;
                }
            }

            if (opaque > 0) {
                // Infinite optical depth: the opaque members alone are seen, averaged.
                std::fill(acc.begin(), acc.end(), 0.);
                for (std::size_t s = i; s < j; ++s) {
                    if (!(samples[s].alpha >= 1.f)) {
                        continue;
                    }
                    const std::size_t nc = std::min(nChan, samples[s].channels.size());
                    for (std::size_t c = 0; c < nc; ++c) {
                        acc[c] += (double)samples[s].channels[c];
                    }
                }
                merged.alpha = 1.f;
                for (std::size_t c = 0; c < nChan; ++c) {
                    merged.channels[c] = (float)(acc[c] / opaque);
                }
            } else {
                const double alpha = -std::expm1(-u);
                const double w = (u > 0.) ? (alpha / u) : 1.;
                merged.alpha = (float)alpha;
                for (std::size_t c = 0; c < nChan; ++c) {
                    merged.channels[c] = (float)(acc[c] * w);
                }
            }
        } else {
            float alphaAcc = 0.f;
            for (std::size_t s = i; s < j; ++s) {
                const float w = 1.f - alphaAcc;
                if (w <= 0.f) {
                    break;
                }
                const std::size_t nc = std::min(nChan, samples[s].channels.size());
                for (std::size_t c = 0; c < nc; ++c) {
                    merged.channels[c] += samples[s].channels[c] * w;
                }
                alphaAcc += samples[s].alpha * w;
            }
            merged.alpha = alphaAcc;
        }
        result.push_back(std::move(merged));
        i = j;
    }

    samples = std::move(result);
} // tidyOverlapping

/**
 * @brief Tidies @p samples, then, when @p mergeTolerance is positive, merges runs whose fronts
 * lie within it of the run's first and whose colours lie within @p colorTolerance of its
 * colour (0 ignores colour) by front-to-back over, and keeps the @p maxSamples nearest when that
 * is positive.
 **/
inline void
optimizeSamples(std::vector<SampleRecord>& samples,
                float mergeTolerance,
                float colorTolerance,
                int maxSamples)
{
    if (samples.empty()) {
        return;
    }
    if (samples.size() > 1) {
        tidyOverlapping(samples);
    }
    std::sort(samples.begin(), samples.end(), [](const SampleRecord& a, const SampleRecord& b) {
        return a.zFront < b.zFront;
    });

    const int count = (int)samples.size();

    if (mergeTolerance > 0.f) {
        std::vector<SampleRecord> merged;
        merged.reserve((std::size_t)count);

        int groupStart = 0;
        while (groupStart < count) {
            int groupEnd = groupStart + 1;
            while (groupEnd < count) {
                const SampleRecord& first = samples[(std::size_t)groupStart];
                const SampleRecord& next = samples[(std::size_t)groupEnd];
                const bool zClose = (next.zFront - first.zFront) <= mergeTolerance;
                const bool cClose = (colorTolerance <= 0.f) || (colorDistance(next.channels, next.alpha, first.channels, first.alpha) <= colorTolerance);
                if (!zClose || !cClose) {
                    break;
                }
                ++groupEnd;
            }

            if ((groupEnd - groupStart) == 1) {
                merged.push_back(std::move(samples[(std::size_t)groupStart]));
            } else {
                const std::size_t nChan = samples[(std::size_t)groupStart].channels.size();
                SampleRecord result;
                result.zFront = 1e30f;
                result.zBack = -1e30f;
                result.alpha = 0.f;
                result.channels.assign(nChan, 0.f);

                float alphaAcc = 0.f;
                for (int s = groupStart; s < groupEnd; ++s) {
                    const SampleRecord& sr = samples[(std::size_t)s];
                    const float w = 1.f - alphaAcc;
                    if (w <= 0.f) {
                        break;
                    }
                    result.zFront = std::min(result.zFront, sr.zFront);
                    result.zBack = std::max(result.zBack, sr.zBack);
                    const std::size_t nc = std::min(nChan, sr.channels.size());
                    for (std::size_t c = 0; c < nc; ++c) {
                        result.channels[c] += sr.channels[c] * w;
                    }
                    alphaAcc += sr.alpha * w;
                }
                result.alpha = alphaAcc;
                merged.push_back(std::move(result));
            }

            groupStart = groupEnd;
        }

        samples = std::move(merged);
    }

    if ((maxSamples > 0) && ((int)samples.size() > maxSamples)) {
        samples.resize((std::size_t)maxSamples);
    }
} // optimizeSamples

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
