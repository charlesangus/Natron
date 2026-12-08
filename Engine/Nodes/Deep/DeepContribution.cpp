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

#include "DeepContribution.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>

#include "Engine/DeepImage.h"
#include "Engine/EffectInstance.h"

NATRON_NAMESPACE_ENTER

namespace DeepContribution {
double
clampAlpha(double a)
{
    return (a < 0.) ? 0. : ((a > 1.) ? 1. : a);
}

bool
FilterJob::checkAborted()
{
    if (abortedFlag.load(std::memory_order_relaxed)) {
        return true;
    }
    if (effect->aborted()) {
        abortedFlag.store(true, std::memory_order_relaxed);

        return true;
    }

    return false;
}

namespace {
    // The share of a homogeneous volumetric sample's contribution lying between the fractions f0 and
    // f1 of its depth range: (1 - a)^f0 - (1 - a)^f1 over a, tending to f1 - f0 as a tends to 0. An
    // opaque sample's whole contribution is in its front piece, since nothing behind it shows.
    double
    volumeShare(double a,
                double f0,
                double f1)
    {
        if (a <= 0.) {
            return f1 - f0;
        }
        if (a >= 1.) {
            return (f0 <= 0.) ? 1. : 0.;
        }
        const double l = std::log1p(-a);

        return (std::exp(f0 * l) - std::exp(f1 * l)) / a;
    }

    // The alpha of the part of a homogeneous volumetric sample of alpha a spanning the fraction f of
    // its depth range.
    float
    pieceDensity(double a,
                 double f)
    {
        if (a <= 0.) {
            return 0.f;
        }
        if (a >= 1.) {
            return 1.f;
        }

        return (float)-std::expm1(f * std::log1p(-a));
    }

    bool
    allValuesZero(const float* rec,
                  int numValues)
    {
        for (int v = 0; v < numValues; ++v) {
            if (rec[kRecValues + v] != 0.f) {
                return false;
            }
        }

        return true;
    }
} // namespace

std::size_t
mergeCoincident(const std::vector<float>& gather,
                int numValues,
                int alphaIndex,
                Scratch& s,
                const std::function<bool()>& aborted,
                std::vector<float>* merged)
{
    const int stride = kRecValues + numValues;
    const std::size_t n = gather.size() / stride;
    const float* src = gather.data();

    merged->clear();
    if (n == 0) {
        return 0;
    }

    s.points.clear();
    s.volumes.clear();
    s.boundaries.clear();
    for (std::size_t i = 0; i < n; ++i) {
        const float* rec = src + (i * stride);
        s.boundaries.push_back(rec[kRecZ]);
        if (rec[kRecZBack] > rec[kRecZ]) {
            s.volumes.push_back((int)i);
            s.boundaries.push_back(rec[kRecZBack]);
        } else {
            s.points.push_back((int)i);
        }
    }
    const auto byFront = [src, stride](int a, int b) {
        return src[((std::size_t)a * stride) + kRecZ] < src[((std::size_t)b * stride) + kRecZ];
    };
    std::sort(s.points.begin(), s.points.end(), byFront);
    std::sort(s.volumes.begin(), s.volumes.end(), byFront);
    std::sort(s.boundaries.begin(), s.boundaries.end());
    s.boundaries.erase(std::unique(s.boundaries.begin(), s.boundaries.end()), s.boundaries.end());

    // Sweeping the boundaries with the set of volumes spanning each interval sums every interval's
    // pieces as it goes, so memory follows the output rather than the pieces of every volume.
    s.active.clear();
    std::size_t nextPoint = 0;
    std::size_t nextVolume = 0;
    const std::size_t numBoundaries = s.boundaries.size();
    // Counting the volumes each boundary visits bounds the time between polls whatever the
    // overlap, while one poll per this many piece computations costs nothing measurable.
    const std::size_t kAbortCheckWork = 1 << 16;
    std::size_t work = 0;
    for (std::size_t k = 0; k < numBoundaries; ++k) {
        const float b = s.boundaries[k];

        work += s.active.size() + 1;
        if (work >= kAbortCheckWork) {
            work = 0;
            if (aborted && aborted()) {
                merged->clear();

                return 0;
            }
        }

        if ((nextPoint < s.points.size()) && (src[((std::size_t)s.points[nextPoint] * stride) + kRecZ] == b)) {
            const std::size_t at = merged->size();
            const float* first = src + ((std::size_t)s.points[nextPoint] * stride);
            merged->insert(merged->end(), first, first + stride);
            float* dst = merged->data() + at;
            dst[kRecZBack] = b;
            double densityWeighted = (double)first[kRecDensity] * first[kRecValues + alphaIndex];
            double alphaSum = first[kRecValues + alphaIndex];
            float densityMax = first[kRecDensity];
            for (++nextPoint; (nextPoint < s.points.size()) && (src[((std::size_t)s.points[nextPoint] * stride) + kRecZ] == b); ++nextPoint) {
                const float* rec = src + ((std::size_t)s.points[nextPoint] * stride);
                for (int v = 0; v < numValues; ++v) {
                    dst[kRecValues + v] += rec[kRecValues + v];
                }
                densityWeighted += (double)rec[kRecDensity] * rec[kRecValues + alphaIndex];
                alphaSum += rec[kRecValues + alphaIndex];
                densityMax = std::max(densityMax, rec[kRecDensity]);
            }
            dst[kRecDensity] = (alphaSum > 0.) ? (float)(densityWeighted / alphaSum) : densityMax;
            if (allValuesZero(dst, numValues)) {
                merged->resize(at);
            }
        }

        for (; (nextVolume < s.volumes.size()) && (src[((std::size_t)s.volumes[nextVolume] * stride) + kRecZ] <= b); ++nextVolume) {
            s.active.push_back(s.volumes[nextVolume]);
        }
        const auto ended = [src, stride, b](int v) {
            return src[((std::size_t)v * stride) + kRecZBack] <= b;
        };
        s.active.erase(std::remove_if(s.active.begin(), s.active.end(), ended), s.active.end());
        if (s.active.empty() || (k + 1 >= numBoundaries)) {
            continue;
        }

        const float back = s.boundaries[k + 1];
        const std::size_t at = merged->size();
        merged->resize(at + stride, 0.f);
        float* dst = merged->data() + at;
        dst[kRecZ] = b;
        dst[kRecZBack] = back;
        double densityWeighted = 0.;
        double alphaSum = 0.;
        float densityMax = 0.f;
        for (std::size_t m = 0; m < s.active.size(); ++m) {
            const float* rec = src + ((std::size_t)s.active[m] * stride);
            const float z = rec[kRecZ];
            const double a = clampAlpha(rec[kRecDensity]);
            const double extent = (double)rec[kRecZBack] - (double)z;
            const double f0 = ((double)b - z) / extent;
            const double f1 = ((double)back - z) / extent;
            const float share = (float)volumeShare(a, f0, f1);
            const float density = pieceDensity(a, f1 - f0);
            const float alpha = rec[kRecValues + alphaIndex] * share;
            for (int v = 0; v < numValues; ++v) {
                dst[kRecValues + v] += rec[kRecValues + v] * share;
            }
            densityWeighted += (double)density * alpha;
            alphaSum += alpha;
            densityMax = std::max(densityMax, density);
        }
        dst[kRecDensity] = (alphaSum > 0.) ? (float)(densityWeighted / alphaSum) : densityMax;
        if (allValuesZero(dst, numValues)) {
            merged->resize(at);
        }
    }

    return merged->size() / stride;
} // mergeCoincident

void
InputSamples::bind(const DeepImage& image)
{
    _channelNames.clear();
    _alphaIndex = -1;
    for (std::map<std::string, DeepChannelBuffer>::const_iterator it = image.getChannels().begin(); it != image.getChannels().end(); ++it) {
        if ((it->first == "Z") || (it->first == "ZBack")) {
            continue;
        }
        if (it->first == "A") {
            _alphaIndex = (int)_channelNames.size();
        }
        _channelNames.push_back(it->first);
    }
    if (_alphaIndex < 0) {
        _alphaIndex = (int)_channelNames.size();
        _channelNames.push_back("A");
    }

    _table = &image.getSampleTable();
    const DeepChannelBuffer* zBuffer = image.getChannel("Z");
    const DeepChannelBuffer* zBackBuffer = image.getChannel("ZBack");
    _zeros.clear();
    if (!zBuffer || !image.getChannel("A")) {
        _zeros.assign((std::size_t)_table->getTotalSampleCount(), 0.f);
    }
    _z = zBuffer ? zBuffer->data() : _zeros.data();
    _zback = zBackBuffer ? zBackBuffer->data() : nullptr;
    _channels.resize(_channelNames.size());
    for (std::size_t c = 0; c < _channelNames.size(); ++c) {
        const DeepChannelBuffer* buffer = image.getChannel(_channelNames[c]);
        _channels[c] = buffer ? buffer->data() : _zeros.data();
    }
    _tidy = image.isTidy();
}

bool
InputSamples::pixel(std::size_t index,
                    PixelScratch& s,
                    DeepPixelView* view) const
{
    const U32 count = _table->getCounts()[index];

    if (count == 0) {
        return false;
    }
    const U64 offset = _table->getOffsets()[index];
    const int numValues = (int)_channels.size();
    s.channels.resize(numValues);
    for (int v = 0; v < numValues; ++v) {
        s.channels[v] = _channels[v] + offset;
    }
    view->z = _z + offset;
    view->zback = _zback ? (_zback + offset) : nullptr;
    view->channels = s.channels.data();
    view->numChannels = numValues;
    view->alphaChannelIndex = _alphaIndex;
    view->numSamples = (int)count;
    if (!_tidy) {
        DeepPixelOps::tidySamples(*view, &s.tidy, &s.work);
        const DeepPixelScratch& tidied = s.tidy;
        *view = tidied.view();
    }

    return view->numSamples > 0;
}

void
appendContributions(const DeepPixelView& view,
                    double weight,
                    bool alphaCorrection,
                    std::vector<float>* gather)
{
    const int numValues = view.numChannels;
    const int alphaIndex = view.alphaChannelIndex;
    const int stride = kRecValues + numValues;
    const std::size_t at = gather->size();

    gather->resize(at + ((std::size_t)view.numSamples * stride));
    float* rec = gather->data() + at;
    double transmittance = 1.;
    for (int k = 0; k < view.numSamples; ++k, rec += stride) {
        const double alpha = clampAlpha(view.channels[alphaIndex][k]);
        rec[kRecZ] = view.z[k];
        rec[kRecZBack] = std::max(view.zbackAt(k), view.z[k]);
        rec[kRecDensity] = (float)alpha;
        const double scale = transmittance * weight;
        for (int v = 0; v < numValues; ++v) {
            rec[kRecValues + v] = (float)(view.channels[v][k] * scale);
        }
        if (alphaCorrection) {
            transmittance *= 1. - alpha;
        }
    }
}

U32
rebuildSamples(const float* merged,
               std::size_t count,
               int numValues,
               int alphaIndex,
               std::vector<float>* out)
{
    const int stride = kRecValues + numValues;
    const int outStride = 2 + numValues;
    double transmittance = 1.;
    U32 written = 0;
    const float* rec = merged;

    // Each contribution becomes a sample whose "over" behind the samples already written
    // reproduces it.
    for (std::size_t k = 0; (k < count) && (transmittance > 1e-9); ++k, rec += stride) {
        const double alphaContribution = rec[kRecValues + alphaIndex];
        const double inverse = 1. / transmittance;
        const std::size_t at = out->size();
        out->resize(at + outStride);
        float* dst = out->data() + at;
        dst[0] = rec[kRecZ];
        dst[1] = rec[kRecZBack];
        for (int v = 0; v < numValues; ++v) {
            dst[2 + v] = (float)(rec[kRecValues + v] * inverse);
        }
        dst[2 + alphaIndex] = (float)clampAlpha(alphaContribution * inverse);
        transmittance -= alphaContribution;
        ++written;
    }

    return written;
}

void
OutputRow::finish(int nonEmpty)
{
    pendingFills.store(nonEmpty, std::memory_order_relaxed);
    if (nonEmpty == 0) {
        rows.releaseSamples();
    }
}

void
OutputRow::fill(int ix,
                int numValues,
                const MutableDeepPixelView& out)
{
    const int outStride = 2 + numValues;
    const float* rec = rows.data.data() + (rows.offsets[ix] * outStride);

    for (int s = 0; s < out.numSamples; ++s, rec += outStride) {
        out.z[s] = rec[0];
        out.zback[s] = rec[1];
        for (int v = 0; v < numValues; ++v) {
            out.channels[v][s] = rec[2 + v];
        }
    }
    if (pendingFills.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        rows.releaseSamples();
    }
}
} // namespace DeepContribution

NATRON_NAMESPACE_EXIT
