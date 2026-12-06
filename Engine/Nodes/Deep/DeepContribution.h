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

#ifndef Engine_Nodes_Deep_DeepContribution_h
#define Engine_Nodes_Deep_DeepContribution_h

#include <Python.h>

#include "Global/Macros.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/DeepPixelOps.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

class DeepImage;
class EffectInstance;
class SampleTable;

/**
 * The contribution form of a deep pixel: every sample is a record of its depths, the alpha it had
 * in its own pixel (which sets how a cut shares out a volumetric sample's contribution), then one
 * contribution per value channel. Contributions add, so records from several pixels can be
 * merged into one tidy front to back list without changing their sum.
 **/
namespace DeepContribution {
enum {
    kRecZ = 0,
    kRecZBack,
    kRecDensity,
    kRecValues
};

struct Scratch {
    std::vector<float> boundaries;
    std::vector<int> points;
    std::vector<int> volumes;
    std::vector<int> active;
};

double clampAlpha(double a);

struct PixelScratch {
    std::vector<const float*> channels;
    DeepPixelScratch tidy;
    DeepTidyWorkspace work;
};

/**
 * The value channels of a deep image, every channel but Z and ZBack with A added when it has
 * none, and the buffers its samples are read from. A missing channel reads as 0, from a buffer
 * this object owns, so it can be neither copied nor moved once bound.
 **/
class InputSamples {
public:
    InputSamples() = default;
    InputSamples(const InputSamples&) = delete;
    InputSamples& operator=(const InputSamples&) = delete;

    void bind(const DeepImage& image);

    const std::vector<std::string>& channelNames() const
    {
        return _channelNames;
    }

    int numValues() const
    {
        return (int)_channelNames.size();
    }

    int alphaIndex() const
    {
        return _alphaIndex;
    }

    /**
     * Points view at the samples of the pixel at index in the image's sample table, tidied into
     * s when the image is not tidy. Returns whether it has any.
     **/
    bool pixel(std::size_t index, PixelScratch& s, DeepPixelView* view) const;

private:
    std::vector<std::string> _channelNames;
    int _alphaIndex = 0;
    const SampleTable* _table = nullptr;
    const float* _z = nullptr;
    const float* _zback = nullptr;
    std::vector<const float*> _channels;
    bool _tidy = false;
    std::vector<float> _zeros;
};

/**
 * Appends a record per sample of the tidy pixel view to gather: its contribution times weight,
 * which with alphaCorrection is its value times the transmittance of the samples in front of it,
 * and without is its value alone.
 **/
void appendContributions(const DeepPixelView& view,
                         double weight,
                         bool alphaCorrection,
                         std::vector<float>* gather);

/**
 * Appends to out, as z, zback then the values of each sample, the samples whose "over" front to
 * back reproduces the count merged records, stopping once they are opaque. Returns how many it
 * appended.
 **/
U32 rebuildSamples(const float* merged,
                   std::size_t count,
                   int numValues,
                   int alphaIndex,
                   std::vector<float>* out);

/**
 * Per-pixel sample lists of one row: counts[i] records starting at record offsets[i] of data.
 **/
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

/**
 * An output row of samples stored as z, zback then the values, computed once by whichever
 * thread first counts it, and freed when its last non-empty pixel has been filled.
 **/
struct OutputRow {
    std::once_flag once;
    std::atomic<int> pendingFills;
    SampleRows rows;

    OutputRow()
        : once()
        , pendingFills(0)
        , rows()
    {
    }

    void finish(int nonEmpty);

    void fill(int ix, int numValues, const MutableDeepPixelView& out);
};

/**
 * The state every deep filter render shares across its threads: the effect polled for an abort,
 * the input and output bounds, and the input's samples. Once any thread sees the abort, every
 * later checkAborted() returns true without polling the effect again.
 **/
class FilterJob {
public:
    const EffectInstance* effect = nullptr;
    RectI inBounds;
    RectI outBounds;
    InputSamples input;
    std::atomic<bool> abortedFlag;

    FilterJob()
        : abortedFlag(false)
    {
    }

    FilterJob(const FilterJob&) = delete;
    FilterJob& operator=(const FilterJob&) = delete;

    bool checkAborted();
};

/**
 * Turns the n records in gather (kRecValues + numValues floats each) into merged, replacing its
 * contents, and returns how many records it holds: volumetric records are cut at every depth where
 * another record starts or ends, records with the same depth range are summed, and records
 * contributing nothing are dropped. The result is sorted front to back. Overlapping volumetric
 * records make the cutting quadratic, so aborted is polled during it; once it returns true the
 * merge stops, leaving merged empty, and 0 is returned.
 **/
std::size_t mergeCoincident(const std::vector<float>& gather,
                            int numValues,
                            int alphaIndex,
                            Scratch& s,
                            const std::function<bool()>& aborted,
                            std::vector<float>* merged);
} // namespace DeepContribution

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepContribution_h
