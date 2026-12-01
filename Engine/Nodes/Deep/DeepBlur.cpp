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

#include "DeepBlur.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepLayers.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kNoPixel = -1;

// A working sample is stride floats: its depths, the alpha the sample had in its own pixel (which
// sets how a cut shares out a volumetric sample's contribution), then one contribution per value
// channel.
enum {
    kRecZ = 0,
    kRecZBack,
    kRecDensity,
    kRecValues
};

int
mapCoordinate(int v,
              int lo,
              int hi,
              DeepBlur::EdgeHandlingEnum mode)
{
    if (hi <= lo) {
        return std::numeric_limits<int>::min();
    }
    if ((v >= lo) && (v < hi)) {
        return v;
    }
    switch (mode) {
    case DeepBlur::eEdgeHandlingClamp:

        return (v < lo) ? lo : (hi - 1);
    case DeepBlur::eEdgeHandlingWrap: {
        const int n = hi - lo;
        int m = (v - lo) % n;
        if (m < 0) {
            m += n;
        }

        return lo + m;
    }
    case DeepBlur::eEdgeHandlingPad:
    default:
        break;
    }

    return std::numeric_limits<int>::min();
}

double
clampAlpha(double a)
{
    return (a < 0.) ? 0. : ((a > 1.) ? 1. : a);
}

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

struct SampleRows {
    std::vector<U32> counts;
    std::vector<std::size_t> offsets;
    std::vector<float> data;

    void releaseSamples()
    {
        std::vector<std::size_t>().swap(offsets);
        std::vector<float>().swap(data);
    }
};

struct MergeParams {
    int numValues = 0;
    int alphaIndex = 0;
    int colorIndex[3] = { -1, -1, -1 };
    int numColors = 0;
    double mergeTolerance = 0.;
    double colorTolerance = 0.;
    int maxSamples = 0;
};

struct MergeScratch {
    std::vector<float> gather;
    std::vector<float> fragments;
    std::vector<float> boundaries;
    std::vector<int> order;
    std::vector<float> coincident;
};

bool
colorsClose(const float* a,
            const float* b,
            const MergeParams& p)
{
    if (p.colorTolerance <= 0.) {
        return true;
    }
    const double alphaA = a[kRecValues + p.alphaIndex];
    const double alphaB = b[kRecValues + p.alphaIndex];
    if ((alphaA < 1e-6) || (alphaB < 1e-6)) {
        return true;
    }
    for (int i = 0; i < p.numColors; ++i) {
        const int c = kRecValues + p.colorIndex[i];
        if (std::fabs((a[c] / alphaA) - (b[c] / alphaB)) > p.colorTolerance) {
            return false;
        }
    }

    return true;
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

// Adds the samples [first, last) of records into dst, which starts as records[first]: the
// contributions sum, the depth range spans all of them, and the alpha a later cut uses is their
// mean weighted by alpha contribution.
void
foldRecords(const float* records,
            std::size_t first,
            std::size_t last,
            const MergeParams& p,
            float* dst)
{
    const int stride = kRecValues + p.numValues;
    double densityWeighted = 0.;
    double alphaSum = 0.;
    float densityMax = 0.f;

    std::copy(records + (first * stride), records + ((first + 1) * stride), dst);
    for (std::size_t i = first; i < last; ++i) {
        const float* rec = records + (i * stride);
        const double alpha = rec[kRecValues + p.alphaIndex];
        if (i > first) {
            dst[kRecZBack] = std::max(dst[kRecZBack], rec[kRecZBack]);
            for (int v = 0; v < p.numValues; ++v) {
                dst[kRecValues + v] += rec[kRecValues + v];
            }
        }
        densityWeighted += rec[kRecDensity] * alpha;
        alphaSum += alpha;
        densityMax = std::max(densityMax, rec[kRecDensity]);
    }
    dst[kRecDensity] = (alphaSum > 0.) ? (float)(densityWeighted / alphaSum) : densityMax;
}

/**
 * Turns the contribution samples in s.gather into a tidy list appended to out, returning how many
 * samples were appended: volumetric samples are cut at every depth where another sample starts or
 * ends, samples with the same depth range are summed, samples contributing nothing are dropped,
 * runs within the merge and colour tolerances are folded together, and when capSamples is set
 * everything behind the last sample Max Samples allows is folded into it. None of these changes
 * the sum of the contributions.
 **/
U32
mergeContributions(MergeScratch& s,
                   const MergeParams& p,
                   bool capSamples,
                   std::vector<float>* out)
{
    const int stride = kRecValues + p.numValues;
    const std::size_t n = s.gather.size() / stride;

    if (n == 0) {
        return 0;
    }

    const float* src = s.gather.data();
    bool anyVolume = false;
    for (std::size_t i = 0; i < n; ++i) {
        if (src[(i * stride) + kRecZBack] > src[(i * stride) + kRecZ]) {
            anyVolume = true;
            break;
        }
    }

    const float* frag = src;
    std::size_t numFrag = n;
    if (anyVolume) {
        s.boundaries.clear();
        for (std::size_t i = 0; i < n; ++i) {
            s.boundaries.push_back(src[(i * stride) + kRecZ]);
            s.boundaries.push_back(src[(i * stride) + kRecZBack]);
        }
        std::sort(s.boundaries.begin(), s.boundaries.end());
        s.boundaries.erase(std::unique(s.boundaries.begin(), s.boundaries.end()), s.boundaries.end());

        s.fragments.clear();
        for (std::size_t i = 0; i < n; ++i) {
            const float* rec = src + (i * stride);
            const float z = rec[kRecZ];
            const float zback = rec[kRecZBack];
            if (zback <= z) {
                const std::size_t at = s.fragments.size();
                s.fragments.insert(s.fragments.end(), rec, rec + stride);
                s.fragments[at + kRecZBack] = z;
                continue;
            }
            const double a = clampAlpha(rec[kRecDensity]);
            const double extent = (double)zback - (double)z;
            std::vector<float>::const_iterator cut = std::upper_bound(s.boundaries.begin(), s.boundaries.end(), z);
            float front = z;
            for (;;) {
                const float back = ((cut != s.boundaries.end()) && (*cut < zback)) ? *cut : zback;
                const double f0 = ((double)front - z) / extent;
                const double f1 = ((double)back - z) / extent;
                const float share = (float)volumeShare(a, f0, f1);
                const std::size_t at = s.fragments.size();
                s.fragments.resize(at + stride);
                float* piece = s.fragments.data() + at;
                piece[kRecZ] = front;
                piece[kRecZBack] = back;
                piece[kRecDensity] = pieceDensity(a, f1 - f0);
                for (int v = 0; v < p.numValues; ++v) {
                    piece[kRecValues + v] = rec[kRecValues + v] * share;
                }
                if (back >= zback) {
                    break;
                }
                front = back;
                ++cut;
            }
        }
        frag = s.fragments.data();
        numFrag = s.fragments.size() / stride;
    } else if (n > 1) {
        s.fragments.assign(src, src + (n * stride));
        for (std::size_t i = 0; i < n; ++i) {
            s.fragments[(i * stride) + kRecZBack] = s.fragments[(i * stride) + kRecZ];
        }
        frag = s.fragments.data();
    }

    s.order.resize(numFrag);
    for (std::size_t i = 0; i < numFrag; ++i) {
        s.order[i] = (int)i;
    }
    std::sort(s.order.begin(), s.order.end(), [frag, stride](int a, int b) {
        const float* ra = frag + ((std::size_t)a * stride);
        const float* rb = frag + ((std::size_t)b * stride);
        if (ra[kRecZ] != rb[kRecZ]) {
            return ra[kRecZ] < rb[kRecZ];
        }

        return ra[kRecZBack] < rb[kRecZBack];
    });

    s.coincident.clear();
    for (std::size_t i = 0; i < numFrag;) {
        const float* first = frag + ((std::size_t)s.order[i] * stride);
        const std::size_t at = s.coincident.size();
        s.coincident.insert(s.coincident.end(), first, first + stride);
        float* dst = s.coincident.data() + at;
        if (dst[kRecZBack] < dst[kRecZ]) {
            dst[kRecZBack] = dst[kRecZ];
        }
        double densityWeighted = (double)first[kRecDensity] * first[kRecValues + p.alphaIndex];
        double alphaSum = first[kRecValues + p.alphaIndex];
        float densityMax = first[kRecDensity];
        std::size_t j = i + 1;
        for (; j < numFrag; ++j) {
            const float* rec = frag + ((std::size_t)s.order[j] * stride);
            if ((rec[kRecZ] != first[kRecZ]) || (rec[kRecZBack] != first[kRecZBack])) {
                break;
            }
            for (int v = 0; v < p.numValues; ++v) {
                dst[kRecValues + v] += rec[kRecValues + v];
            }
            densityWeighted += (double)rec[kRecDensity] * rec[kRecValues + p.alphaIndex];
            alphaSum += rec[kRecValues + p.alphaIndex];
            densityMax = std::max(densityMax, rec[kRecDensity]);
        }
        dst[kRecDensity] = (alphaSum > 0.) ? (float)(densityWeighted / alphaSum) : densityMax;
        if (allValuesZero(dst, p.numValues)) {
            s.coincident.resize(at);
        }
        i = j;
    }

    const float* merged = s.coincident.data();
    const std::size_t numMerged = s.coincident.size() / stride;
    const std::size_t outStart = out->size();
    U32 count = 0;
    for (std::size_t i = 0; i < numMerged;) {
        std::size_t j = i + 1;
        if (p.mergeTolerance > 0.) {
            const float* head = merged + (i * stride);
            while ((j < numMerged) && (((double)merged[(j * stride) + kRecZ] - head[kRecZ]) <= p.mergeTolerance) && colorsClose(merged + (j * stride), head, p)) {
                ++j;
            }
        }
        const std::size_t at = out->size();
        out->resize(at + stride);
        foldRecords(merged, i, j, p, out->data() + at);
        ++count;
        i = j;
    }

    if (capSamples && (p.maxSamples > 0) && (count > (U32)p.maxSamples)) {
        const std::size_t keep = (std::size_t)p.maxSamples;
        std::vector<float> tail(out->begin() + outStart + ((keep - 1) * stride), out->end());
        foldRecords(tail.data(), 0, tail.size() / stride, p, out->data() + outStart + ((keep - 1) * stride));
        out->resize(outStart + (keep * stride));
        count = (U32)keep;
    }

    return count;
} // mergeContributions

struct XRow {
    std::once_flag once;
    std::atomic<int> uses;
    SampleRows rows;

    XRow()
        : once()
        , uses(0)
        , rows()
    {
    }
};

struct YRow {
    std::once_flag once;
    std::atomic<int> pendingFills;
    SampleRows rows;

    YRow()
        : once()
        , pendingFills(0)
        , rows()
    {
    }
};

/**
 * The shared state of one render: the input's samples, the kernel, and the rows of each pass,
 * each computed once by whichever thread first needs it and freed once its last reader is done.
 **/
class BlurJob {
public:
    const EffectInstance* effect = nullptr;
    RectI inBounds;
    RectI outBounds;
    const SampleTable* table = nullptr;
    const float* inZ = nullptr;
    const float* inZBack = nullptr;
    std::vector<const float*> inChannels;
    bool inputTidy = false;
    bool alphaCorrection = true;
    std::vector<char> selected;
    std::vector<float> weightsX;
    std::vector<float> weightsY;
    int rx = 0;
    int ry = 0;
    std::vector<int> columnKeys;
    std::vector<int> rowKeys;
    MergeParams merge;
    std::unique_ptr<XRow[]> xrows;
    std::unique_ptr<YRow[]> yrows;
    std::atomic<bool> abortedFlag;

    BlurJob()
        : abortedFlag(false)
    {
    }

    int recordStride() const
    {
        return kRecValues + merge.numValues;
    }

    int outputStride() const
    {
        return 2 + merge.numValues;
    }

    bool checkAborted()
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

    void countRowUses()
    {
        const int height = outBounds.height();

        for (int i = 0; i < height; ++i) {
            for (int j = -ry; j <= ry; ++j) {
                const int key = rowKeys[i + ry + j];
                if (key != kNoPixel) {
                    xrows[key].uses.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
    }

    // The contributions of every pixel of input row key, front to back.
    void convertInputRow(int key,
                         SampleRows* conv)
    {
        const int width = inBounds.width();
        const int stride = recordStride();
        const int numValues = merge.numValues;
        const int alphaIndex = merge.alphaIndex;
        const std::vector<U32>& counts = table->getCounts();
        const std::vector<U64>& offsets = table->getOffsets();
        std::vector<const float*> channels(numValues);
        DeepPixelScratch tidy;
        DeepTidyWorkspace work;

        conv->counts.assign(width, 0);
        conv->offsets.assign(width, 0);
        for (int c = 0; c < width; ++c) {
            const std::size_t index = ((std::size_t)key * width) + c;
            const U32 count = counts[index];
            conv->offsets[c] = conv->data.size() / stride;
            if (count == 0) {
                continue;
            }
            const U64 offset = offsets[index];
            DeepPixelView view;
            view.z = inZ + offset;
            view.zback = inZBack ? (inZBack + offset) : nullptr;
            for (int v = 0; v < numValues; ++v) {
                channels[v] = inChannels[v] + offset;
            }
            view.channels = channels.data();
            view.numChannels = numValues;
            view.alphaChannelIndex = alphaIndex;
            view.numSamples = (int)count;
            if (!inputTidy) {
                DeepPixelOps::tidySamples(view, &tidy, &work);
                const DeepPixelScratch& tidied = tidy;
                view = tidied.view();
            }

            const std::size_t at = conv->data.size();
            conv->data.resize(at + ((std::size_t)view.numSamples * stride));
            float* rec = conv->data.data() + at;
            double transmittance = 1.;
            for (int s = 0; s < view.numSamples; ++s) {
                const double alpha = clampAlpha(view.channels[alphaIndex][s]);
                rec[kRecZ] = view.z[s];
                rec[kRecZBack] = std::max(view.zbackAt(s), view.z[s]);
                rec[kRecDensity] = (float)alpha;
                for (int v = 0; v < numValues; ++v) {
                    rec[kRecValues + v] = (float)(view.channels[v][s] * transmittance);
                }
                if (alphaCorrection) {
                    transmittance *= 1. - alpha;
                }
                rec += stride;
            }
            conv->counts[c] = (U32)view.numSamples;
        }
    } // convertInputRow

    // Appends the samples of one gathered pixel to s.gather, weighted: by weight for the blurred
    // channels, and only from the centre pixel for the others.
    void appendWeighted(const float* rec,
                        U32 count,
                        float weight,
                        bool centre,
                        MergeScratch& s) const
    {
        const int stride = recordStride();
        const int numValues = merge.numValues;
        const float other = centre ? 1.f : 0.f;
        const std::size_t at = s.gather.size();

        s.gather.resize(at + ((std::size_t)count * stride));
        float* dst = s.gather.data() + at;
        for (U32 k = 0; k < count; ++k) {
            dst[kRecZ] = rec[kRecZ];
            dst[kRecZBack] = rec[kRecZBack];
            dst[kRecDensity] = rec[kRecDensity];
            for (int v = 0; v < numValues; ++v) {
                dst[kRecValues + v] = rec[kRecValues + v] * (selected[v] ? weight : other);
            }
            dst += stride;
            rec += stride;
        }
    }

    void computeXRow(int key)
    {
        SampleRows& out = xrows[key].rows;
        const int width = outBounds.width();

        out.counts.assign(width, 0);
        out.offsets.assign(width, 0);
        if (checkAborted()) {
            return;
        }

        SampleRows conv;
        convertInputRow(key, &conv);

        const int stride = recordStride();
        MergeScratch scratch;
        for (int i = 0; i < width; ++i) {
            if (((i & 15) == 0) && checkAborted()) {
                return;
            }
            scratch.gather.clear();
            for (int k = -rx; k <= rx; ++k) {
                const int c = columnKeys[i + rx + k];
                if ((c == kNoPixel) || (conv.counts[c] == 0)) {
                    continue;
                }
                appendWeighted(conv.data.data() + (conv.offsets[c] * stride), conv.counts[c], weightsX[k + rx], k == 0, scratch);
            }
            out.offsets[i] = out.data.size() / stride;
            out.counts[i] = mergeContributions(scratch, merge, false, &out.data);
        }
    }

    void computeYRow(int i)
    {
        YRow& row = yrows[i];
        SampleRows& out = row.rows;
        const int width = outBounds.width();

        out.counts.assign(width, 0);
        out.offsets.assign(width, 0);

        for (int j = -ry; j <= ry; ++j) {
            const int key = rowKeys[i + ry + j];
            if (key != kNoPixel) {
                std::call_once(xrows[key].once, [this, key]() { computeXRow(key); });
            }
        }

        const int stride = recordStride();
        const int outStride = outputStride();
        const int numValues = merge.numValues;
        const int alphaIndex = merge.alphaIndex;
        MergeScratch scratch;
        std::vector<float> merged;
        int nonEmpty = 0;
        for (int x = 0; x < width; ++x) {
            if (((x & 15) == 0) && checkAborted()) {
                break;
            }
            scratch.gather.clear();
            for (int j = -ry; j <= ry; ++j) {
                const int key = rowKeys[i + ry + j];
                if (key == kNoPixel) {
                    continue;
                }
                const SampleRows& source = xrows[key].rows;
                if (source.counts[x] == 0) {
                    continue;
                }
                appendWeighted(source.data.data() + (source.offsets[x] * stride), source.counts[x], weightsY[j + ry], j == 0, scratch);
            }
            merged.clear();
            const U32 count = mergeContributions(scratch, merge, true, &merged);

            out.offsets[x] = out.data.size() / outStride;
            if (!alphaCorrection) {
                out.data.insert(out.data.end(), (std::size_t)count * outStride, 0.f);
                float* dst = out.data.data() + (out.offsets[x] * outStride);
                const float* rec = merged.data();
                for (U32 s = 0; s < count; ++s, rec += stride, dst += outStride) {
                    dst[0] = rec[kRecZ];
                    dst[1] = rec[kRecZBack];
                    std::copy(rec + kRecValues, rec + kRecValues + numValues, dst + 2);
                    dst[2 + alphaIndex] = (float)clampAlpha(dst[2 + alphaIndex]);
                }
                out.counts[x] = count;
                if (count > 0) {
                    ++nonEmpty;
                }
                continue;
            }
            // Each contribution becomes a sample whose "over" behind the samples already written
            // reproduces it.
            double transmittance = 1.;
            U32 written = 0;
            const float* rec = merged.data();
            for (U32 s = 0; (s < count) && (transmittance > 1e-9); ++s, rec += stride) {
                const double alphaContribution = rec[kRecValues + alphaIndex];
                const double inverse = 1. / transmittance;
                const std::size_t at = out.data.size();
                out.data.resize(at + outStride);
                float* dst = out.data.data() + at;
                dst[0] = rec[kRecZ];
                dst[1] = rec[kRecZBack];
                for (int v = 0; v < numValues; ++v) {
                    dst[2 + v] = (float)(rec[kRecValues + v] * inverse);
                }
                dst[2 + alphaIndex] = (float)clampAlpha(alphaContribution * inverse);
                transmittance -= alphaContribution;
                ++written;
            }
            out.counts[x] = written;
            if (written > 0) {
                ++nonEmpty;
            }
        }

        for (int j = -ry; j <= ry; ++j) {
            const int key = rowKeys[i + ry + j];
            if ((key != kNoPixel) && (xrows[key].uses.fetch_sub(1, std::memory_order_acq_rel) == 1)) {
                SampleRows().counts.swap(xrows[key].rows.counts);
                xrows[key].rows.releaseSamples();
            }
        }

        row.pendingFills.store(nonEmpty, std::memory_order_relaxed);
        if (nonEmpty == 0) {
            out.releaseSamples();
        }
    } // computeYRow

    U32 count(int x,
              int y)
    {
        const int i = y - outBounds.y1;
        YRow& row = yrows[i];

        std::call_once(row.once, [this, i]() { computeYRow(i); });

        return row.rows.counts[x - outBounds.x1];
    }

    void fill(int x,
              int y,
              const MutableDeepPixelView& out)
    {
        YRow& row = yrows[y - outBounds.y1];
        const int ix = x - outBounds.x1;
        const int outStride = outputStride();
        const int numValues = merge.numValues;
        const float* rec = row.rows.data.data() + (row.rows.offsets[ix] * outStride);

        for (int s = 0; s < out.numSamples; ++s, rec += outStride) {
            out.z[s] = rec[0];
            out.zback[s] = rec[1];
            for (int v = 0; v < numValues; ++v) {
                out.channels[v][s] = rec[2 + v];
            }
        }
        if (row.pendingFills.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            row.rows.releaseSamples();
        }
    }
};
} // anonymous namespace

int
DeepBlur::kernelRadius(double radiusInPixels)
{
    if (!(radiusInPixels > 0.)) {
        return 0;
    }

    return (int)std::ceil(radiusInPixels);
}

std::vector<float>
DeepBlur::kernelWeights(FilterEnum filter,
                        KernelQualityEnum quality,
                        double radiusInPixels)
{
    const int radius = kernelRadius(radiusInPixels);

    if (radius == 0) {
        return std::vector<float>(1, 1.f);
    }

    const int width = (2 * radius) + 1;
    std::vector<double> weights(width, 0.);
    if (filter == eFilterBox) {
        const double half = radiusInPixels + 0.5;
        for (int k = -radius; k <= radius; ++k) {
            const double covered = std::min((double)k + 0.5, half) - std::max((double)k - 0.5, -half);
            weights[k + radius] = std::max(covered, 0.) / (2. * half);
        }
    } else {
        const double sigma = std::max(radiusInPixels / 3., 0.001);
        if (quality == eKernelQualityHigh) {
            const double coverage = 3.5 * sigma;
            const double step = (2. * coverage) / width;
            const double scale = std::sqrt(2.) * sigma;
            for (int i = 0; i < width; ++i) {
                const double lo = -coverage + (i * step);
                weights[i] = 0.5 * (std::erf((lo + step) / scale) - std::erf(lo / scale));
            }
        } else {
            const double norm = 1. / (sigma * std::sqrt(2. * M_PI));
            for (int k = -radius; k <= radius; ++k) {
                weights[k + radius] = std::exp(-((double)k * k) / (2. * sigma * sigma)) * norm;
            }
        }
        if (quality != eKernelQualityLow) {
            double sum = 0.;
            for (int i = 0; i < width; ++i) {
                sum += weights[i];
            }
            if (sum > 0.) {
                for (int i = 0; i < width; ++i) {
                    weights[i] /= sum;
                }
            }
        }
    }

    return std::vector<float>(weights.begin(), weights.end());
} // DeepBlur::kernelWeights

void
DeepBlur::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobChannelSetPtr channels = createKnob<KnobChannelSet>(tr("Channels"));
    channels->setName(kDeepBlurParamChannels);
    channels->setAnimationEnabled(false);
    channels->setIsMetadataSlave(true);
    {
        std::vector<ChannelSetRow> all(1);
        all[0].mode = ChannelSetRow::eModeAll;
        channels->setDefaultValue(channels->encodeRows(all));
    }
    channels->setHintToolTip(tr("The channels blurred. Alpha is always blurred, since it carries the coverage; "
                                "every other channel keeps each pixel's own flattened value."));
    page->addKnob(channels);
    _channels = channels;

    KnobChoicePtr filter = createKnob<KnobChoice>(tr("Filter"));
    filter->setName(kDeepBlurParamFilter);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kDeepBlurParamFilterBox, tr("Box").toStdString(),
                                       tr("Every pixel within the blur radius weighs the same.").toStdString()));
        options.push_back(ChoiceOption(kDeepBlurParamFilterGaussian, tr("Gaussian").toStdString(),
                                       tr("A Gaussian whose standard deviation is a third of the blur radius.").toStdString()));
        filter->populateChoices(options);
    }
    filter->setDefaultValue((int)eFilterGaussian);
    filter->setHintToolTip(tr("The shape of the blur kernel."));
    page->addKnob(filter);
    _filter = filter;

    KnobDoublePtr blurWidth = createKnob<KnobDouble>(tr("Blur Width"));
    blurWidth->setName(kDeepBlurParamBlurWidth);
    blurWidth->setMinimum(0.);
    blurWidth->setDisplayMinimum(0.);
    blurWidth->setDisplayMaximum(100.);
    blurWidth->setDefaultValue(1.);
    blurWidth->setHintToolTip(tr("Horizontal blur radius in pixels. The Gaussian's standard deviation is a third "
                                 "of it. The cost of a pixel grows with the radius and with the number of "
                                 "distinct depths it gathers."));
    page->addKnob(blurWidth);
    _blurWidth = blurWidth;

    KnobDoublePtr blurHeight = createKnob<KnobDouble>(tr("Blur Height"));
    blurHeight->setName(kDeepBlurParamBlurHeight);
    blurHeight->setMinimum(0.);
    blurHeight->setDisplayMinimum(0.);
    blurHeight->setDisplayMaximum(100.);
    blurHeight->setDefaultValue(1.);
    blurHeight->setHintToolTip(tr("Vertical blur radius in pixels. The Gaussian's standard deviation is a third of it."));
    page->addKnob(blurHeight);
    _blurHeight = blurHeight;

    KnobChoicePtr kernelQuality = createKnob<KnobChoice>(tr("Kernel Quality"));
    kernelQuality->setName(kDeepBlurParamKernelQuality);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kDeepBlurParamKernelQualityLow, tr("Low").toStdString(),
                                       tr("The Gaussian sampled at pixel centres, unnormalised: its weights do not "
                                          "sum to exactly 1, so the result is slightly lighter or darker.")
                                           .toStdString()));
        options.push_back(ChoiceOption(kDeepBlurParamKernelQualityMedium, tr("Medium").toStdString(),
                                       tr("The Gaussian sampled at pixel centres, normalised to sum 1.").toStdString()));
        options.push_back(ChoiceOption(kDeepBlurParamKernelQualityHigh, tr("High").toStdString(),
                                       tr("The Gaussian integrated over each pixel's share of plus and minus 3.5 "
                                          "standard deviations, normalised to sum 1.")
                                           .toStdString()));
        kernelQuality->populateChoices(options);
    }
    kernelQuality->setDefaultValue((int)eKernelQualityMedium);
    kernelQuality->setHintToolTip(tr("How the Gaussian's weights are computed. The box ignores it."));
    page->addKnob(kernelQuality);
    _kernelQuality = kernelQuality;

    KnobBoolPtr alphaCorrection = createKnob<KnobBool>(tr("Alpha Correction"));
    alphaCorrection->setName(kDeepBlurParamAlphaCorrection);
    alphaCorrection->setDefaultValue(true);
    alphaCorrection->setHintToolTip(tr("Gather what each neighbouring sample contributes to its pixel's flattened value, "
                                       "so that the result flattens to the blur of the flattened Source and a fully "
                                       "covered region stays fully covered. Off, the neighbours' samples are gathered "
                                       "as they are, scaled by the kernel, and composite over one another: the result "
                                       "flattens darker and less covered wherever samples from different depths meet."));
    page->addKnob(alphaCorrection);
    _alphaCorrection = alphaCorrection;

    KnobChoicePtr edgeHandling = createKnob<KnobChoice>(tr("Edge Handling"));
    edgeHandling->setName(kDeepBlurParamEdgeHandling);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kDeepBlurParamEdgeHandlingPad, tr("Pad").toStdString(),
                                       tr("Outside the Source there are no samples: the blur spreads past its "
                                          "edges and fades there.")
                                           .toStdString()));
        options.push_back(ChoiceOption(kDeepBlurParamEdgeHandlingClamp, tr("Clamp").toStdString(),
                                       tr("Outside the Source, its nearest edge pixel repeats.").toStdString()));
        options.push_back(ChoiceOption(kDeepBlurParamEdgeHandlingWrap, tr("Wrap").toStdString(),
                                       tr("Outside the Source, the Source repeats, so the blur wraps around from "
                                          "the opposite edge.")
                                           .toStdString()));
        edgeHandling->populateChoices(options);
    }
    edgeHandling->setDefaultValue((int)eEdgeHandlingPad);
    edgeHandling->setHintToolTip(tr("What the blur reads past the edges of the Source's region of definition. "
                                    "Clamp and Wrap keep the region of definition; Pad grows it by the blur radius."));
    page->addKnob(edgeHandling);
    _edgeHandling = edgeHandling;

    KnobIntPtr maxSamples = createKnob<KnobInt>(tr("Max Samples"));
    maxSamples->setName(kDeepBlurParamMaxSamples);
    maxSamples->setMinimum(0);
    maxSamples->setDisplayMinimum(0);
    maxSamples->setDisplayMaximum(500);
    maxSamples->setDefaultValue(100);
    maxSamples->setHintToolTip(tr("The most samples an output pixel keeps; the samples behind the last one allowed "
                                  "are merged into it, so the flattened result does not change. 0 keeps every sample."));
    page->addKnob(maxSamples);
    _maxSamples = maxSamples;

    KnobDoublePtr mergeTolerance = createKnob<KnobDouble>(tr("Merge Tolerance"));
    mergeTolerance->setName(kDeepBlurParamMergeTolerance);
    mergeTolerance->setMinimum(0.);
    mergeTolerance->setDisplayMinimum(0.);
    mergeTolerance->setDisplayMaximum(1.);
    mergeTolerance->setDefaultValue(0.001);
    mergeTolerance->setHintToolTip(tr("Neighbouring samples whose front depth lies within this distance of the front "
                                      "of the first of them are merged into one sample spanning their depths. 0 "
                                      "merges only samples at the same depth."));
    page->addKnob(mergeTolerance);
    _mergeTolerance = mergeTolerance;

    KnobDoublePtr colorTolerance = createKnob<KnobDouble>(tr("Color Tolerance"));
    colorTolerance->setName(kDeepBlurParamColorTolerance);
    colorTolerance->setMinimum(0.);
    colorTolerance->setDisplayMinimum(0.);
    colorTolerance->setDisplayMaximum(0.1);
    colorTolerance->setDefaultValue(0.01);
    colorTolerance->setHintToolTip(tr("Samples within Merge Tolerance are merged only if their unpremultiplied red, "
                                      "green and blue differ by no more than this. 0 merges by depth alone."));
    page->addKnob(colorTolerance);
    _colorTolerance = colorTolerance;

    NodePtr node = getNode();
    if (node) {
        node->declareLayerKnob(channels, 0, LayerKnobSpec::eRoleInputBound);
    }
} // DeepBlur::initializeKnobs

DeepBlur::Settings
DeepBlur::readSettings(double time) const
{
    Settings settings;
    KnobChoicePtr filter = _filter.lock();
    KnobChoicePtr kernelQuality = _kernelQuality.lock();
    KnobChoicePtr edgeHandling = _edgeHandling.lock();
    KnobBoolPtr alphaCorrection = _alphaCorrection.lock();
    KnobDoublePtr blurWidth = _blurWidth.lock();
    KnobDoublePtr blurHeight = _blurHeight.lock();
    KnobIntPtr maxSamples = _maxSamples.lock();
    KnobDoublePtr mergeTolerance = _mergeTolerance.lock();
    KnobDoublePtr colorTolerance = _colorTolerance.lock();

    settings.filter = filter ? (FilterEnum)filter->getValueAtTime(time) : eFilterGaussian;
    settings.quality = kernelQuality ? (KernelQualityEnum)kernelQuality->getValueAtTime(time) : eKernelQualityMedium;
    settings.edgeHandling = edgeHandling ? (EdgeHandlingEnum)edgeHandling->getValueAtTime(time) : eEdgeHandlingPad;
    settings.alphaCorrection = alphaCorrection ? alphaCorrection->getValueAtTime(time) : true;
    settings.blurWidth = blurWidth ? std::max(0., blurWidth->getValueAtTime(time)) : 0.;
    settings.blurHeight = blurHeight ? std::max(0., blurHeight->getValueAtTime(time)) : 0.;
    settings.maxSamples = maxSamples ? std::max(0, maxSamples->getValueAtTime(time)) : 0;
    settings.mergeTolerance = mergeTolerance ? std::max(0., mergeTolerance->getValueAtTime(time)) : 0.;
    settings.colorTolerance = colorTolerance ? std::max(0., colorTolerance->getValueAtTime(time)) : 0.;

    return settings;
}

void
DeepBlur::canonicalReach(const Settings& settings,
                         const RenderScale& scale,
                         double par,
                         double* dx,
                         double* dy)
{
    const OfxPointD rs = scale.toOfxPointD();
    const int rx = kernelRadius(settings.blurWidth * rs.x);
    const int ry = kernelRadius(settings.blurHeight * rs.y);

    *dx = (rs.x > 0.) ? ((rx / rs.x) * par) : 0.;
    *dy = (rs.y > 0.) ? (ry / rs.y) : 0.;
}

StatusEnum
DeepBlur::getRegionOfDefinition(U64 /*hash*/,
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
    const StatusEnum status = input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, rod, &isProjectFormat);
    if (status == eStatusFailed) {
        return status;
    }

    const Settings settings = readSettings(time);
    if ((settings.edgeHandling == eEdgeHandlingPad) && !rod->isNull()) {
        const auto metadata = getRenderMetadata(time, view);
        const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
        double dx = 0.;
        double dy = 0.;
        canonicalReach(settings, scale, par, &dx, &dy);
        rod->x1 -= dx;
        rod->x2 += dx;
        rod->y1 -= dy;
        rod->y2 += dy;
    }

    return eStatusOK;
}

void
DeepBlur::getRegionsOfInterest(double time,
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

    const Settings settings = readSettings(time);
    const auto metadata = getRenderMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    double dx = 0.;
    double dy = 0.;
    canonicalReach(settings, scale, par, &dx, &dy);
    if ((dx == 0.) && (dy == 0.)) {
        return;
    }

    RectD roi(renderWindow.x1 - dx, renderWindow.y1 - dy, renderWindow.x2 + dx, renderWindow.y2 + dy);
    if (settings.edgeHandling != eEdgeHandlingPad) {
        RectD inputRod;
        bool isProjectFormat = false;
        if (input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, &inputRod, &isProjectFormat) != eStatusFailed) {
            if (settings.edgeHandling == eEdgeHandlingClamp) {
                roi = roi.intersect(inputRod);
            } else if (!inputRod.contains(roi)) {
                roi = inputRod;
            }
        }
    }
    (*ret)[input] = roi;
}

Route
DeepBlur::route(double time,
                ViewIdx /*view*/)
{
    const Settings settings = readSettings(time);

    if ((kernelRadius(settings.blurWidth) == 0) && (kernelRadius(settings.blurHeight) == 0)) {
        return Route::input(0, time);
    }

    return Route::none();
}

std::vector<char>
DeepBlur::selectedChannels(double time,
                           ViewIdx view,
                           const std::vector<std::string>& channelNames)
{
    std::vector<char> selected(channelNames.size(), 0);
    KnobChannelSetPtr channels = _channels.lock();

    if (!channels) {
        std::fill(selected.begin(), selected.end(), 1);

        return selected;
    }

    std::list<ImageLayerDesc> present;
    getPresentLayers(time, view, 0, &present);

    std::vector<std::string> names;
    const ImageLayerDesc rgba = ImageLayerDesc::getRGBAComponents();
    const std::vector<ResolvedLayer> resolved = channels->resolve(present);
    for (std::vector<ResolvedLayer>::const_iterator it = resolved.begin(); it != resolved.end(); ++it) {
        if (it->desc.isColorLayer()) {
            for (int bit = 0; bit < 3; ++bit) {
                if (it->channels[bit]) {
                    names.push_back(DeepLayers::channelName(rgba, bit));
                }
            }
            continue;
        }
        for (int c = 0; c < it->desc.getNumComponents(); ++c) {
            if ((c >= 4) || it->isChannelSelected(c)) {
                names.push_back(DeepLayers::channelName(it->desc, c));
            }
        }
    }

    for (std::size_t i = 0; i < channelNames.size(); ++i) {
        selected[i] = (channelNames[i] == "A") || (std::find(names.begin(), names.end(), channelNames[i]) != names.end());
    }

    return selected;
} // DeepBlur::selectedChannels

StatusEnum
DeepBlur::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr input = getInput(0) ? args.getInputDeepImage(0) : DeepImagePtr();

    if (!input || !args.outputDeepImage) {
        setPersistentMessage(eMessageTypeError, tr("No deep data to blur: nothing is connected to Source.").toStdString());

        return eStatusFailed;
    }

    const Settings settings = readSettings(args.time);
    const OfxPointD rs = args.scale.toOfxPointD();
    const double radiusX = settings.blurWidth * rs.x;
    const double radiusY = settings.blurHeight * rs.y;
    const int rx = kernelRadius(radiusX);
    const int ry = kernelRadius(radiusY);

    clearPersistentMessage(false);
    if ((rx == 0) && (ry == 0)) {
        return renderDeepReshapingChannels(args, input, std::vector<std::string>(), std::vector<std::string>());
    }

    std::vector<std::string> channelNames;
    int alphaIndex = -1;
    for (std::map<std::string, DeepChannelBuffer>::const_iterator it = input->getChannels().begin(); it != input->getChannels().end(); ++it) {
        if ((it->first == "Z") || (it->first == "ZBack")) {
            continue;
        }
        if (it->first == "A") {
            alphaIndex = (int)channelNames.size();
        }
        channelNames.push_back(it->first);
    }
    if (alphaIndex < 0) {
        alphaIndex = (int)channelNames.size();
        channelNames.push_back("A");
    }

    const SampleTable& table = input->getSampleTable();
    std::vector<float> zeros;
    const DeepChannelBuffer* zBuffer = input->getChannel("Z");
    const DeepChannelBuffer* zBackBuffer = input->getChannel("ZBack");
    if (!zBuffer || !input->getChannel("A")) {
        zeros.assign((std::size_t)table.getTotalSampleCount(), 0.f);
    }

    BlurJob job;
    job.effect = this;
    job.inBounds = input->getBounds();
    job.outBounds = args.outputDeepImage->getBounds();
    job.table = &table;
    job.inZ = zBuffer ? zBuffer->data() : zeros.data();
    job.inZBack = zBackBuffer ? zBackBuffer->data() : nullptr;
    job.inChannels.resize(channelNames.size());
    for (std::size_t c = 0; c < channelNames.size(); ++c) {
        const DeepChannelBuffer* buffer = input->getChannel(channelNames[c]);
        job.inChannels[c] = buffer ? buffer->data() : zeros.data();
    }
    job.inputTidy = input->isTidy();
    job.alphaCorrection = settings.alphaCorrection;
    job.selected = selectedChannels(args.time, args.view, channelNames);
    job.rx = rx;
    job.ry = ry;
    job.weightsX = kernelWeights(settings.filter, settings.quality, radiusX);
    job.weightsY = kernelWeights(settings.filter, settings.quality, radiusY);

    job.merge.numValues = (int)channelNames.size();
    job.merge.alphaIndex = alphaIndex;
    {
        const char* const colorNames[3] = { "R", "G", "B" };
        for (int i = 0; i < 3; ++i) {
            const std::vector<std::string>::const_iterator found = std::find(channelNames.begin(), channelNames.end(), colorNames[i]);
            if (found != channelNames.end()) {
                job.merge.colorIndex[job.merge.numColors++] = (int)(found - channelNames.begin());
            }
        }
        for (int c = 0; (c < (int)channelNames.size()) && (job.merge.numColors == 0); ++c) {
            if (c != alphaIndex) {
                job.merge.colorIndex[job.merge.numColors++] = c;
            }
        }
    }
    job.merge.mergeTolerance = settings.mergeTolerance;
    job.merge.colorTolerance = settings.colorTolerance;
    job.merge.maxSamples = settings.maxSamples;

    RectI edges = job.inBounds;
    if (settings.edgeHandling != eEdgeHandlingPad) {
        RectD inputRod;
        bool isProjectFormat = false;
        EffectInstancePtr inputEffect = getInput(0);
        if (inputEffect && (inputEffect->getRegionOfDefinition_public(inputEffect->getRenderHash(), args.time, args.scale, args.view, &inputRod, &isProjectFormat) != eStatusFailed)) {
            const auto metadata = getRenderMetadata(args.time, args.view);
            const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
            edges = inputRod.toPixelEnclosing(args.mipmapLevel, par);
        }
    }

    const RectI& ib = job.inBounds;
    const RectI& ob = job.outBounds;
    job.columnKeys.resize((std::size_t)ob.width() + (2 * rx));
    for (int i = 0; i < (int)job.columnKeys.size(); ++i) {
        const int m = mapCoordinate(ob.x1 - rx + i, edges.x1, edges.x2, settings.edgeHandling);
        job.columnKeys[i] = ((m >= ib.x1) && (m < ib.x2)) ? (m - ib.x1) : kNoPixel;
    }
    job.rowKeys.resize((std::size_t)ob.height() + (2 * ry));
    for (int i = 0; i < (int)job.rowKeys.size(); ++i) {
        const int m = mapCoordinate(ob.y1 - ry + i, edges.y1, edges.y2, settings.edgeHandling);
        job.rowKeys[i] = ((m >= ib.y1) && (m < ib.y2)) ? (m - ib.y1) : kNoPixel;
    }

    job.xrows.reset(new XRow[std::max(ib.height(), 0)]);
    job.yrows.reset(new YRow[std::max(ob.height(), 0)]);
    job.countRowUses();

    BlurJob* const jobPtr = &job;
    const StatusEnum status = renderDeepTwoPass(args, channelNames, alphaIndex, [jobPtr](int x, int y) -> U32 { return jobPtr->count(x, y); }, [jobPtr](int x, int y, const MutableDeepPixelView& out) { jobPtr->fill(x, y, out); }, true);

    if (job.abortedFlag.load()) {
        return eStatusFailed;
    }

    return status;
} // DeepBlur::renderDeep

NATRON_NAMESPACE_EXIT
