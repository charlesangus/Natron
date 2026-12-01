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

#include "DeepTransform.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

using TransformMath::Mat3;
using TransformMath::Point3;

namespace {
// A working sample is stride floats: its depths, the alpha the sample had in its own pixel (which
// sets how a cut shares out a volumetric sample's contribution), then one contribution per value
// channel.
enum {
    kRecZ = 0,
    kRecZBack,
    kRecDensity,
    kRecValues
};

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

double
snapToInteger(double v)
{
    const double r = std::round(v);

    return (std::fabs(v - r) < 1e-6) ? r : v;
}

struct PixelWeight {
    int key;
    double weight;
};

struct Scratch {
    std::vector<PixelWeight> weights;
    std::vector<float> gather;
    std::vector<float> boundaries;
    std::vector<float> fragments;
    std::vector<int> order;
    std::vector<float> merged;
    std::vector<const float*> channels;
    DeepPixelScratch tidy;
    DeepTidyWorkspace work;
};

struct OutputRow {
    std::once_flag once;
    std::atomic<int> pendingFills;
    std::vector<U32> counts;
    std::vector<std::size_t> offsets;
    std::vector<float> data;

    OutputRow()
        : once()
        , pendingFills(0)
        , counts()
        , offsets()
        , data()
    {
    }

    void releaseSamples()
    {
        std::vector<std::size_t>().swap(offsets);
        std::vector<float>().swap(data);
    }
};

/**
 * The shared state of one render: the input's samples, the inverse pixel matrices sampled with
 * their weights, and the output rows, each computed once by whichever thread first counts it and
 * freed once its last pixel is filled.
 **/
class TransformJob {
public:
    const EffectInstance* effect = nullptr;
    RectI inBounds;
    RectI outBounds;
    const SampleTable* table = nullptr;
    const float* inZ = nullptr;
    const float* inZBack = nullptr;
    std::vector<const float*> inChannels;
    bool inputTidy = false;
    int numValues = 0;
    int alphaIndex = 0;
    DeepTransform::FilterEnum filter = DeepTransform::eFilterBox;
    int subsamples = 1;
    std::vector<Mat3> matrices;
    std::vector<double> matrixWeights;
    std::unique_ptr<OutputRow[]> rows;
    std::atomic<bool> abortedFlag;

    TransformJob()
        : abortedFlag(false)
    {
    }

    int recordStride() const
    {
        return kRecValues + numValues;
    }

    int outputStride() const
    {
        return 2 + numValues;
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

    void addWeight(double px,
                   double py,
                   double weight,
                   Scratch& s) const
    {
        if (!(weight != 0.) || !std::isfinite(px) || !std::isfinite(py)) {
            return;
        }
        const double fx = std::floor(px);
        const double fy = std::floor(py);
        if ((fx < inBounds.x1) || (fx >= inBounds.x2) || (fy < inBounds.y1) || (fy >= inBounds.y2)) {
            return;
        }
        const int key = (((int)fy - inBounds.y1) * inBounds.width()) + ((int)fx - inBounds.x1);
        if (!s.weights.empty() && (s.weights.back().key == key)) {
            s.weights.back().weight += weight;
        } else {
            s.weights.push_back(PixelWeight { key, weight });
        }
    }

    // The weight of every input pixel output pixel (x, y) reads, merged per pixel, and the total
    // weight its samples would carry were each of them inside the input.
    double gatherWeights(int x,
                         int y,
                         Scratch& s) const
    {
        double total = 0.;

        s.weights.clear();
        for (std::size_t m = 0; m < matrices.size(); ++m) {
            const Mat3& M = matrices[m];
            const double a = matrixWeights[m];
            if (filter == DeepTransform::eFilterBox) {
                const int n = subsamples;
                for (int j = 0; j < n; ++j) {
                    const double py = y + ((j + 0.5) / n);
                    for (int i = 0; i < n; ++i) {
                        const Point3 q = M * Point3(x + ((i + 0.5) / n), py, 1.);
                        total += a;
                        if (q.z > 0.) {
                            addWeight(q.x / q.z, q.y / q.z, a, s);
                        }
                    }
                }
                continue;
            }
            const Point3 q = M * Point3(x + 0.5, y + 0.5, 1.);
            total += a;
            if (!(q.z > 0.)) {
                continue;
            }
            const double qx = q.x / q.z;
            const double qy = q.y / q.z;
            if (filter == DeepTransform::eFilterImpulse) {
                addWeight(qx, qy, a, s);
                continue;
            }
            const double fx = qx - 0.5;
            const double fy = qy - 0.5;
            const double x0 = std::floor(fx);
            const double y0 = std::floor(fy);
            const double tx = fx - x0;
            const double ty = fy - y0;
            addWeight(x0, y0, a * (1. - tx) * (1. - ty), s);
            addWeight(x0 + 1., y0, a * tx * (1. - ty), s);
            addWeight(x0, y0 + 1., a * (1. - tx) * ty, s);
            addWeight(x0 + 1., y0 + 1., a * tx * ty, s);
        }

        if (s.weights.size() > 1) {
            std::sort(s.weights.begin(), s.weights.end(), [](const PixelWeight& l, const PixelWeight& r) { return l.key < r.key; });
            std::size_t kept = 0;
            for (std::size_t i = 1; i < s.weights.size(); ++i) {
                if (s.weights[i].key == s.weights[kept].key) {
                    s.weights[kept].weight += s.weights[i].weight;
                } else {
                    s.weights[++kept] = s.weights[i];
                }
            }
            s.weights.resize(kept + 1);
        }

        return total;
    }

    // The samples of input pixel key, tidied when the input is not; false when it has none.
    bool inputPixel(int key,
                    Scratch& s,
                    DeepPixelView* view) const
    {
        const U32 count = table->getCounts()[key];

        if (count == 0) {
            return false;
        }
        const U64 offset = table->getOffsets()[key];
        s.channels.resize(numValues);
        for (int v = 0; v < numValues; ++v) {
            s.channels[v] = inChannels[v] + offset;
        }
        view->z = inZ + offset;
        view->zback = inZBack ? (inZBack + offset) : nullptr;
        view->channels = s.channels.data();
        view->numChannels = numValues;
        view->alphaChannelIndex = alphaIndex;
        view->numSamples = (int)count;
        if (!inputTidy) {
            DeepPixelOps::tidySamples(*view, &s.tidy, &s.work);
            const DeepPixelScratch& tidied = s.tidy;
            *view = tidied.view();
        }

        return view->numSamples > 0;
    }

    U32 copyPixel(int key,
                  Scratch& s,
                  std::vector<float>* out) const
    {
        DeepPixelView view;

        if (!inputPixel(key, s, &view)) {
            return 0;
        }
        const int outStride = outputStride();
        const std::size_t at = out->size();
        out->resize(at + ((std::size_t)view.numSamples * outStride));
        float* dst = out->data() + at;
        for (int k = 0; k < view.numSamples; ++k, dst += outStride) {
            dst[0] = view.z[k];
            dst[1] = view.zbackAt(k);
            for (int v = 0; v < numValues; ++v) {
                dst[2 + v] = view.channels[v][k];
            }
        }

        return (U32)view.numSamples;
    }

    /**
     * Sorts the contribution samples in s.gather into s.merged, front to back, returning how many
     * there are: volumetric samples are cut at every depth where another sample starts or ends,
     * samples with the same depth range are summed, and samples contributing nothing are dropped.
     * None of these changes the sum of the contributions.
     **/
    std::size_t mergeContributions(Scratch& s) const
    {
        const int stride = recordStride();
        const std::size_t n = s.gather.size() / stride;

        s.merged.clear();
        if (n == 0) {
            return 0;
        }

        const float* src = s.gather.data();
        s.boundaries.clear();
        for (std::size_t i = 0; i < n; ++i) {
            if (src[(i * stride) + kRecZBack] > src[(i * stride) + kRecZ]) {
                s.boundaries.push_back(src[(i * stride) + kRecZ]);
                s.boundaries.push_back(src[(i * stride) + kRecZBack]);
            }
        }

        const float* frag = src;
        std::size_t numFrag = n;
        if (!s.boundaries.empty()) {
            for (std::size_t i = 0; i < n; ++i) {
                if (src[(i * stride) + kRecZBack] <= src[(i * stride) + kRecZ]) {
                    s.boundaries.push_back(src[(i * stride) + kRecZ]);
                }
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
                    for (int v = 0; v < numValues; ++v) {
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

        std::size_t count = 0;
        for (std::size_t i = 0; i < numFrag;) {
            const float* first = frag + ((std::size_t)s.order[i] * stride);
            const std::size_t at = s.merged.size();
            s.merged.insert(s.merged.end(), first, first + stride);
            float* dst = s.merged.data() + at;
            std::size_t j = i + 1;
            for (; j < numFrag; ++j) {
                const float* rec = frag + ((std::size_t)s.order[j] * stride);
                if ((rec[kRecZ] != first[kRecZ]) || (rec[kRecZBack] != first[kRecZBack])) {
                    break;
                }
                for (int v = 0; v < numValues; ++v) {
                    dst[kRecValues + v] += rec[kRecValues + v];
                }
            }
            bool allZero = true;
            for (int v = 0; (v < numValues) && allZero; ++v) {
                allZero = (dst[kRecValues + v] == 0.f);
            }
            if (allZero) {
                s.merged.resize(at);
            } else {
                ++count;
            }
            i = j;
        }

        return count;
    } // mergeContributions

    U32 gatherPixel(double total,
                    Scratch& s,
                    std::vector<float>* out) const
    {
        const int stride = recordStride();

        s.gather.clear();
        for (std::size_t e = 0; e < s.weights.size(); ++e) {
            const double weight = s.weights[e].weight / total;
            DeepPixelView view;
            if ((weight == 0.) || !inputPixel(s.weights[e].key, s, &view)) {
                continue;
            }
            const std::size_t at = s.gather.size();
            s.gather.resize(at + ((std::size_t)view.numSamples * stride));
            float* rec = s.gather.data() + at;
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
                transmittance *= 1. - alpha;
            }
        }

        const std::size_t count = mergeContributions(s);
        const int outStride = outputStride();
        double transmittance = 1.;
        U32 written = 0;
        const float* rec = s.merged.data();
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
    } // gatherPixel

    void computeRow(int i)
    {
        OutputRow& row = rows[i];
        const int width = outBounds.width();
        const int y = outBounds.y1 + i;
        const int outStride = outputStride();
        Scratch s;
        int nonEmpty = 0;

        row.counts.assign(width, 0);
        row.offsets.assign(width, 0);
        for (int ix = 0; ix < width; ++ix) {
            if (((ix & 15) == 0) && checkAborted()) {
                break;
            }
            row.offsets[ix] = row.data.size() / outStride;
            const double total = gatherWeights(outBounds.x1 + ix, y, s);
            if (s.weights.empty() || !(total > 0.)) {
                continue;
            }
            const U32 count = ((s.weights.size() == 1) && (s.weights[0].weight == total)) ? copyPixel(s.weights[0].key, s, &row.data) : gatherPixel(total, s, &row.data);
            row.counts[ix] = count;
            if (count > 0) {
                ++nonEmpty;
            }
        }

        row.pendingFills.store(nonEmpty, std::memory_order_relaxed);
        if (nonEmpty == 0) {
            row.releaseSamples();
        }
    }

    U32 count(int x,
              int y)
    {
        const int i = y - outBounds.y1;
        OutputRow& row = rows[i];

        std::call_once(row.once, [this, i]() { computeRow(i); });

        return row.counts[x - outBounds.x1];
    }

    void fill(int x,
              int y,
              const MutableDeepPixelView& out)
    {
        OutputRow& row = rows[y - outBounds.y1];
        const int ix = x - outBounds.x1;
        const int outStride = outputStride();
        const float* rec = row.data.data() + (row.offsets[ix] * outStride);

        for (int s = 0; s < out.numSamples; ++s, rec += outStride) {
            out.z[s] = rec[0];
            out.zback[s] = rec[1];
            for (int v = 0; v < numValues; ++v) {
                out.channels[v][s] = rec[2 + v];
            }
        }
        if (row.pendingFills.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            row.releaseSamples();
        }
    }
};
} // anonymous namespace

void
DeepTransform::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobDoublePtr translate = createKnob<KnobDouble>(tr("Translate"), 2);
    translate->setName(kDeepTransformParamTranslate);
    translate->setValueRole(eValueRoleTranslate);
    translate->setHintToolTip(tr("Translation along the x and y axes in pixels. Whole-pixel translations move "
                                 "every sample exactly, without resampling. Can also be adjusted by dragging "
                                 "the center handle in the Viewer."));
    translate->setSpatial(true);
    translate->setDefaultValuesAreNormalized(true);
    translate->disableSlider();
    for (int d = 0; d < 2; ++d) {
        translate->setMinimum(-DBL_MAX, d);
        translate->setMaximum(DBL_MAX, d);
        translate->setDisplayMinimum(-10000., d);
        translate->setDisplayMaximum(10000., d);
        translate->setIncrement(10., d);
        translate->setDefaultValue(0., d);
    }
    page->addKnob(translate);
    _translate = translate;

    KnobDoublePtr rotate = createKnob<KnobDouble>(tr("Rotate"));
    rotate->setName(kDeepTransformParamRotate);
    rotate->setValueRole(eValueRoleRotate);
    rotate->setHintToolTip(tr("Rotation angle in degrees around the Center. Can also be adjusted by dragging the "
                              "rotation bar in the Viewer."));
    rotate->setMinimum(-DBL_MAX);
    rotate->setMaximum(DBL_MAX);
    rotate->setDisplayMinimum(-180.);
    rotate->setDisplayMaximum(180.);
    rotate->setIncrement(0.1);
    rotate->setDefaultValue(0.);
    page->addKnob(rotate);
    _rotate = rotate;

    KnobDoublePtr scale = createKnob<KnobDouble>(tr("Scale"), 2);
    scale->setName(kDeepTransformParamScale);
    scale->setValueRole(eValueRoleScale);
    scale->setHintToolTip(tr("Scale factor along the x and y axes, about the Center. Can also be adjusted by "
                             "dragging the outer circle or the diameter handles in the Viewer."));
    scale->setCanAutoFoldDimensions(true);
    for (int d = 0; d < 2; ++d) {
        scale->setMinimum(-10000., d);
        scale->setMaximum(10000., d);
        scale->setDisplayMinimum(0.1, d);
        scale->setDisplayMaximum(10., d);
        scale->setIncrement(0.01, d);
        scale->setDefaultValue(1., d);
    }
    page->addKnob(scale);
    _scale = scale;

    KnobDoublePtr skewX = createKnob<KnobDouble>(tr("Skew X"));
    skewX->setName(kDeepTransformParamSkewX);
    skewX->setValueRole(eValueRoleSkew);
    skewX->setHintToolTip(tr("Skew along the x axis. Can also be adjusted by dragging the skew bar in the Viewer."));
    skewX->setMinimum(-DBL_MAX);
    skewX->setMaximum(DBL_MAX);
    skewX->setDisplayMinimum(-1.);
    skewX->setDisplayMaximum(1.);
    skewX->setIncrement(0.01);
    skewX->setDefaultValue(0.);
    page->addKnob(skewX);
    _skewX = skewX;

    KnobDoublePtr skewY = createKnob<KnobDouble>(tr("Skew Y"));
    skewY->setName(kDeepTransformParamSkewY);
    skewY->setValueRole(eValueRoleSkew);
    skewY->setHintToolTip(tr("Skew along the y axis."));
    skewY->setMinimum(-DBL_MAX);
    skewY->setMaximum(DBL_MAX);
    skewY->setDisplayMinimum(-1.);
    skewY->setDisplayMaximum(1.);
    skewY->setIncrement(0.01);
    skewY->setDefaultValue(0.);
    page->addKnob(skewY);
    _skewY = skewY;

    KnobChoicePtr skewOrder = createKnob<KnobChoice>(tr("Skew Order"));
    skewOrder->setName(kDeepTransformParamSkewOrder);
    skewOrder->setHintToolTip(tr("The order in which the skews are applied: X then Y, or Y then X."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("XY", "XY", ""));
        options.push_back(ChoiceOption("YX", "YX", ""));
        skewOrder->populateChoices(options);
    }
    skewOrder->setDefaultValue(0);
    page->addKnob(skewOrder);
    _skewOrder = skewOrder;

    KnobDoublePtr amount = createKnob<KnobDouble>(tr("Transform Amount"));
    amount->setName(kDeepTransformParamAmount);
    amount->setHintToolTip(tr("How much of the transform to apply: 0 leaves the image where it is, 1 applies the "
                              "full transform."));
    amount->setMinimum(-DBL_MAX);
    amount->setMaximum(DBL_MAX);
    amount->setDisplayMinimum(0.);
    amount->setDisplayMaximum(1.);
    amount->setIncrement(0.01);
    amount->setDefaultValue(1.);
    page->addKnob(amount);
    _amount = amount;

    KnobDoublePtr center = createKnob<KnobDouble>(tr("Center"), 2);
    center->setName(kDeepTransformParamCenter);
    center->setHintToolTip(tr("Center of rotation, scale and skew."));
    center->setSpatial(true);
    center->setDefaultValuesAreNormalized(true);
    center->disableSlider();
    for (int d = 0; d < 2; ++d) {
        center->setMinimum(-DBL_MAX, d);
        center->setMaximum(DBL_MAX, d);
        center->setDisplayMinimum(-10000., d);
        center->setDisplayMaximum(10000., d);
        center->setIncrement(1., d);
        center->setDefaultValue(0.5, d);
    }
    center->setAddNewLine(false);
    center->setSpacingBetweenItems(1);
    page->addKnob(center);
    _center = center;

    KnobButtonPtr resetCenterButton = createKnob<KnobButton>(tr("Reset Center"));
    resetCenterButton->setName(kDeepTransformParamResetCenter);
    resetCenterButton->setHintToolTip(tr("Move the Center to the middle of the Source's region of definition, "
                                         "changing Translate so that the image does not move."));
    page->addKnob(resetCenterButton);
    _resetCenter = resetCenterButton;

    KnobBoolPtr centerChanged = createKnob<KnobBool>(std::string(kDeepTransformParamCenterChanged));
    centerChanged->setName(kDeepTransformParamCenterChanged);
    centerChanged->setDefaultValue(false);
    centerChanged->setSecretByDefault(true);
    centerChanged->setDefaultAllDimensionsEnabled(false);
    centerChanged->setAnimationEnabled(false);
    centerChanged->setEvaluateOnChange(false);
    page->addKnob(centerChanged);
    _centerChanged = centerChanged;

    KnobBoolPtr invert = createKnob<KnobBool>(tr("Invert"));
    invert->setName(kDeepTransformParamInvert);
    invert->setHintToolTip(tr("Apply the inverse of the transform."));
    invert->setDefaultValue(false);
    page->addKnob(invert);
    _invert = invert;

    KnobChoicePtr filter = createKnob<KnobChoice>(tr("Filter"));
    filter->setName(kDeepTransformParamFilter);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kDeepTransformParamFilterImpulse, tr("Impulse").toStdString(),
                                       tr("Each output pixel takes the samples of the input pixel under its "
                                          "centre, unchanged. Hard-edged and aliased, but no sample is ever "
                                          "blended.")
                                           .toStdString()));
        options.push_back(ChoiceOption(kDeepTransformParamFilterBox, tr("Box").toStdString(),
                                       tr("Each output pixel gathers the input pixels it covers, weighted by the "
                                          "share of a grid of Supersampling x Supersampling points over it that "
                                          "lands in each. Edges are antialiased, and an output pixel covering a "
                                          "single input pixel keeps its samples unchanged.")
                                           .toStdString()));
        options.push_back(ChoiceOption(kDeepTransformParamFilterBilinear, tr("Bilinear").toStdString(),
                                       tr("Each output pixel gathers the four input pixels around the point its "
                                          "centre maps to, with bilinear weights. Smoother when enlarging; it "
                                          "aliases when shrinking.")
                                           .toStdString()));
        filter->populateChoices(options);
    }
    filter->setDefaultValue((int)eFilterBox);
    filter->setHintToolTip(tr("How the input pixels an output pixel maps onto are weighted. Samples are never "
                              "interpolated: each keeps its depth, and the weights only scale what it contributes. "
                              "Filters with negative lobes are not offered, as a negative contribution has no "
                              "meaning for a deep sample."));
    filter->setAddNewLine(false);
    filter->setSpacingBetweenItems(1);
    page->addKnob(filter);
    _filter = filter;

    KnobIntPtr supersampling = createKnob<KnobInt>(tr("Supersampling"));
    supersampling->setName(kDeepTransformParamSupersampling);
    supersampling->setMinimum(1);
    supersampling->setDisplayMinimum(1);
    supersampling->setDisplayMaximum(16);
    supersampling->setDefaultValue(4);
    supersampling->setHintToolTip(tr("The Box filter's points per output pixel along each axis. When the "
                                     "transform shrinks the image, the count grows with the shrink so that the "
                                     "points stay at least this dense over the input pixels. Higher values give "
                                     "finer edge coverage; the cost grows with its square."));
    page->addKnob(supersampling);
    _supersampling = supersampling;

    KnobDoublePtr motionBlur = createKnob<KnobDouble>(tr("Motion Blur"));
    motionBlur->setName(kDeepTransformParamMotionBlur);
    motionBlur->setHintToolTip(tr("Quality of the motion blur. 0 disables it, 1 is a good value: the transform is "
                                  "sampled 40 times per output pixel over the shutter. Each sampled position adds "
                                  "the input pixels it maps onto, so long motion gathers many samples."));
    motionBlur->setMinimum(0.);
    motionBlur->setMaximum(100.);
    motionBlur->setDisplayMinimum(0.);
    motionBlur->setDisplayMaximum(4.);
    motionBlur->setIncrement(0.01);
    motionBlur->setDefaultValue(0.);
    page->addKnob(motionBlur);
    _motionBlur = motionBlur;

    KnobBoolPtr directionalBlur = createKnob<KnobBool>(tr("Directional Blur"));
    directionalBlur->setName(kDeepTransformParamDirectionalBlur);
    directionalBlur->setHintToolTip(tr("Blur from the untransformed image to the transformed one, each parameter "
                                       "interpolated linearly, instead of over the shutter. Motion Blur must be "
                                       "non-zero."));
    directionalBlur->setDefaultValue(false);
    page->addKnob(directionalBlur);
    _directionalBlur = directionalBlur;

    KnobDoublePtr shutter = createKnob<KnobDouble>(tr("Shutter"));
    shutter->setName(kDeepTransformParamShutter);
    shutter->setHintToolTip(tr("How long, in frames, the shutter stays open."));
    shutter->setMinimum(0.);
    shutter->setMaximum(2.);
    shutter->setDisplayMinimum(0.);
    shutter->setDisplayMaximum(2.);
    shutter->setIncrement(0.01);
    shutter->setDefaultValue(0.5);
    page->addKnob(shutter);
    _shutter = shutter;

    KnobChoicePtr shutterOffset = createKnob<KnobChoice>(tr("Shutter Offset"));
    shutterOffset->setName(kDeepTransformParamShutterOffset);
    shutterOffset->setHintToolTip(tr(kResamplerParamShutterOffsetHint));
    {
        const std::vector<Resampler::ChoiceOption>& offsets = Resampler::shutterOffsetOptions();
        std::vector<ChoiceOption> options;
        for (std::size_t i = 0; i < offsets.size(); ++i) {
            options.push_back(ChoiceOption(offsets[i].id, offsets[i].label, offsets[i].hint));
        }
        shutterOffset->populateChoices(options);
    }
    shutterOffset->setDefaultValue((int)Resampler::eShutterOffsetStart);
    page->addKnob(shutterOffset);
    _shutterOffset = shutterOffset;

    KnobDoublePtr shutterCustomOffset = createKnob<KnobDouble>(tr("Shutter Custom Offset"));
    shutterCustomOffset->setName(kDeepTransformParamShutterCustomOffset);
    shutterCustomOffset->setHintToolTip(tr(kResamplerParamShutterCustomOffsetHint));
    shutterCustomOffset->setMinimum(-1.);
    shutterCustomOffset->setMaximum(1.);
    shutterCustomOffset->setDisplayMinimum(-1.);
    shutterCustomOffset->setDisplayMaximum(1.);
    shutterCustomOffset->setIncrement(0.1);
    shutterCustomOffset->setDefaultValue(0.);
    page->addKnob(shutterCustomOffset);
    _shutterCustomOffset = shutterCustomOffset;

    updateShutterEnabled();

    NodePtr node = getNode();
    if (node) {
        node->addTransformInteract(translate, scale, KnobBoolPtr(), rotate, skewX, skewY, skewOrder, center, invert);
    }
} // DeepTransform::initializeKnobs

DeepTransform::Settings
DeepTransform::readSettings(double time) const
{
    Settings settings;
    TransformMath::TransformParams& p = settings.transform;
    KnobDoublePtr translate = _translate.lock();
    KnobDoublePtr rotate = _rotate.lock();
    KnobDoublePtr scale = _scale.lock();
    KnobDoublePtr skewX = _skewX.lock();
    KnobDoublePtr skewY = _skewY.lock();
    KnobChoicePtr skewOrder = _skewOrder.lock();
    KnobDoublePtr amount = _amount.lock();
    KnobDoublePtr center = _center.lock();
    KnobBoolPtr invert = _invert.lock();
    KnobChoicePtr filter = _filter.lock();
    KnobIntPtr supersampling = _supersampling.lock();
    KnobDoublePtr motionBlur = _motionBlur.lock();
    KnobBoolPtr directionalBlur = _directionalBlur.lock();
    KnobDoublePtr shutter = _shutter.lock();
    KnobChoicePtr shutterOffset = _shutterOffset.lock();
    KnobDoublePtr shutterCustomOffset = _shutterCustomOffset.lock();

    if (translate) {
        p.translateX = translate->getValueAtTime(time, 0);
        p.translateY = translate->getValueAtTime(time, 1);
    }
    if (rotate) {
        p.rotate = rotate->getValueAtTime(time);
    }
    if (scale) {
        p.scaleX = scale->getValueAtTime(time, 0);
        p.scaleY = scale->getValueAtTime(time, 1);
    }
    if (skewX) {
        p.skewX = skewX->getValueAtTime(time);
    }
    if (skewY) {
        p.skewY = skewY->getValueAtTime(time);
    }
    if (skewOrder) {
        p.skewOrderYX = skewOrder->getValueAtTime(time) != 0;
    }
    if (amount) {
        p.amount = amount->getValueAtTime(time);
    }
    if (center) {
        p.centerX = center->getValueAtTime(time, 0);
        p.centerY = center->getValueAtTime(time, 1);
    }
    settings.invert = invert ? invert->getValueAtTime(time) : false;
    settings.filter = filter ? (FilterEnum)filter->getValueAtTime(time) : eFilterBox;
    settings.supersampling = supersampling ? std::max(1, supersampling->getValueAtTime(time)) : 1;

    Resampler::BlurSettings& blur = settings.blur;
    blur.motionBlur = motionBlur ? std::max(0., motionBlur->getValueAtTime(time)) : 0.;
    blur.directionalBlur = directionalBlur ? directionalBlur->getValueAtTime(time) : false;
    blur.shutter = shutter ? shutter->getValueAtTime(time) : 0.;
    blur.shutterOffset = shutterOffset ? (Resampler::ShutterOffsetEnum)shutterOffset->getValueAtTime(time) : Resampler::eShutterOffsetStart;
    blur.shutterCustomOffset = shutterCustomOffset ? shutterCustomOffset->getValueAtTime(time) : 0.;
    // Resampler blurs directionally whenever the flag is set and over the shutter whenever it is
    // open, whatever the quality, so both are cleared here unless Motion Blur asks for them.
    if (blur.motionBlur == 0.) {
        blur.directionalBlur = false;
        blur.shutter = 0.;
    } else if (blur.directionalBlur) {
        blur.shutter = 0.;
    }

    return settings;
} // DeepTransform::readSettings

bool
DeepTransform::isIdentity(const Settings& settings)
{
    if ((settings.blur.motionBlur != 0.) && (settings.blur.shutter != 0.)) {
        return false;
    }

    return TransformMath::isIdentity(settings.transform);
}

Resampler::CanonicalTransformFn
DeepTransform::canonicalTransform() const
{
    return [this](double time, double amount, bool invert, Mat3* matrix) -> bool {
        *matrix = TransformMath::inverseTransformCanonical(readSettings(time).transform, amount, invert);

        return true;
    };
}

RectD
DeepTransform::projectRect() const
{
    Format format;

    getApp()->getProject()->getProjectDefaultFormat(&format);
    RectI pixel;
    pixel.x1 = format.x1;
    pixel.x2 = format.x2;
    pixel.y1 = format.y1;
    pixel.y2 = format.y2;

    return pixel.toCanonical_noClipping(0, format.getPixelAspectRatio());
}

void
DeepTransform::updateShutterEnabled()
{
    KnobBoolPtr directionalBlur = _directionalBlur.lock();

    if (!directionalBlur) {
        return;
    }
    const bool enabled = !directionalBlur->getValue();
    KnobDoublePtr shutter = _shutter.lock();
    KnobChoicePtr shutterOffset = _shutterOffset.lock();
    KnobDoublePtr shutterCustomOffset = _shutterCustomOffset.lock();
    if (shutter) {
        shutter->setAllDimensionsEnabled(enabled);
    }
    if (shutterOffset) {
        shutterOffset->setAllDimensionsEnabled(enabled);
    }
    if (shutterCustomOffset) {
        shutterCustomOffset->setAllDimensionsEnabled(enabled);
    }
}

void
DeepTransform::resetCenter(double time)
{
    KnobDoublePtr center = _center.lock();
    KnobDoublePtr translate = _translate.lock();
    EffectInstancePtr input = getInput(0);

    if (!center || !input) {
        return;
    }
    RectD rod;
    bool isProjectFormat = false;
    if (input->getRegionOfDefinition_public(input->getRenderHash(), time, RenderScale::identity, ViewIdx(0), &rod, &isProjectFormat) == eStatusFailed) {
        return;
    }
    if (rod.isInfinite()) {
        return;
    }
    if (rod.isNull()) {
        rod = projectRect();
    }

    const TransformMath::TransformParams p = readSettings(time).transform;
    const double newCenterX = (rod.x1 + rod.x2) / 2;
    const double newCenterY = (rod.y1 + rod.y2) / 2;
    if ((newCenterX == p.centerX) && (newCenterY == p.centerY)) {
        return;
    }

    double sx, sy;
    TransformMath::effectiveScale(p.scaleX, p.scaleY, p.scaleUniform, &sx, &sy);
    const double rot = TransformMath::toRadians(p.rotate);
    const Mat3 rInv = TransformMath::rotation(-rot) * TransformMath::skewXY(p.skewX, p.skewY, p.skewOrderYX) * TransformMath::scale(sx, sy);
    const double dxrot = newCenterX - p.centerX;
    const double dyrot = newCenterY - p.centerY;
    Point3 dRot = rInv * Point3(dxrot, dyrot, 1.);
    if (dRot.z != 0) {
        dRot.x /= dRot.z;
        dRot.y /= dRot.z;
    }

    beginChanges();
    center->setValues(newCenterX, newCenterY, ViewSpec::all(), eValueChangedReasonPluginEdited);
    if (translate) {
        translate->setValues(p.translateX + dRot.x - dxrot, p.translateY + dRot.y - dyrot, ViewSpec::all(), eValueChangedReasonPluginEdited);
    }
    endChanges();
} // DeepTransform::resetCenter

bool
DeepTransform::knobChanged(KnobI* k,
                           ValueChangedReasonEnum reason,
                           ViewSpec /*view*/,
                           double time,
                           bool /*originatedFromMainThread*/)
{
    KnobButtonPtr resetCenterButton = _resetCenter.lock();
    KnobBoolPtr centerChanged = _centerChanged.lock();

    if (resetCenterButton && (k == resetCenterButton.get())) {
        resetCenter(time);
        if (centerChanged && centerChanged->getValue()) {
            centerChanged->setValue(false);
        }

        return true;
    }
    KnobDoublePtr center = _center.lock();
    if (center && (k == center.get())) {
        const bool edited = (reason == eValueChangedReasonUserEdited) || (reason == eValueChangedReasonPluginEdited) || (reason == eValueChangedReasonNatronGuiEdited) || (reason == eValueChangedReasonNatronInternalEdited);
        if (edited && centerChanged && !centerChanged->getValue()) {
            centerChanged->setValue(true);
        }

        return true;
    }
    KnobBoolPtr directionalBlur = _directionalBlur.lock();
    if (directionalBlur && (k == directionalBlur.get())) {
        updateShutterEnabled();

        return true;
    }

    return false;
} // DeepTransform::knobChanged

void
DeepTransform::onKnobsLoaded()
{
    updateShutterEnabled();
}

void
DeepTransform::onInputChanged(int inputNo)
{
    KnobBoolPtr centerChanged = _centerChanged.lock();

    if ((inputNo != 0) || !getInput(0) || !centerChanged || centerChanged->getValue()) {
        return;
    }
    resetCenter(getApp()->getTimeLine()->currentFrame());
}

StatusEnum
DeepTransform::getRegionOfDefinition(U64 /*hash*/,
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
    RectD srcRoD;
    const StatusEnum status = input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, &srcRoD, &isProjectFormat);
    if (status == eStatusFailed) {
        return status;
    }
    *rod = srcRoD;

    const Settings settings = readSettings(time);
    if (isIdentity(settings) || srcRoD.isNull()) {
        return eStatusOK;
    }

    const auto metadata = getRenderMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    const OfxPointD rs = scale.toOfxPointD();
    if (settings.filter == eFilterBilinear) {
        Resampler::expandRoD(par, rs.x, rs.y, EdgeMode::Black, &srcRoD);
    }

    Resampler::RegionParams params;
    params.invert = settings.invert;
    params.blur = settings.blur;
    params.filter = Resampler::eFilterBox;
    params.edgeMode = EdgeMode::Stretch;
    params.isIdentity = false;
    Resampler::getRegionOfDefinition(canonicalTransform(), srcRoD, time, par, rs.x, rs.y, params, rod);
    if (!rod->isInfinite()) {
        rod->x1 = snapToInteger(rod->x1);
        rod->y1 = snapToInteger(rod->y1);
        rod->x2 = snapToInteger(rod->x2);
        rod->y2 = snapToInteger(rod->y2);
    }

    return eStatusOK;
} // DeepTransform::getRegionOfDefinition

void
DeepTransform::getRegionsOfInterest(double time,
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
    if (isIdentity(settings)) {
        return;
    }

    RectD srcRoD;
    bool isProjectFormat = false;
    if (input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, &srcRoD, &isProjectFormat) == eStatusFailed) {
        srcRoD = RectD();
    }
    const auto metadata = getRenderMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    const OfxPointD rs = scale.toOfxPointD();

    Resampler::RegionParams params;
    params.invert = settings.invert;
    params.blur = settings.blur;
    params.filter = (settings.filter == eFilterBilinear) ? Resampler::eFilterBilinear : Resampler::eFilterBox;
    params.edgeMode = EdgeMode::Stretch;
    params.isIdentity = false;
    RectD roi;
    Resampler::getRegionOfInterest(canonicalTransform(), renderWindow, srcRoD, projectRect(), time, par, par, rs.x, rs.y, params, &roi);
    (*ret)[input] = roi;
} // DeepTransform::getRegionsOfInterest

Route
DeepTransform::route(double time,
                     ViewIdx /*view*/)
{
    if (isIdentity(readSettings(time))) {
        return Route::input(0, time);
    }

    return Route::none();
}

StatusEnum
DeepTransform::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr input = getInput(0) ? args.getInputDeepImage(0) : DeepImagePtr();

    if (!input || !args.outputDeepImage) {
        setPersistentMessage(eMessageTypeError, tr("No deep data to transform: nothing is connected to Source.").toStdString());

        return eStatusFailed;
    }

    const Settings settings = readSettings(args.time);
    clearPersistentMessage(false);
    if (isIdentity(settings)) {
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

    const auto metadata = getRenderMetadata(args.time, args.view);
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    const OfxPointD rs = args.scale.toOfxPointD();
    Resampler::SamplingTransforms sampling;
    Resampler::buildSamplingTransforms(canonicalTransform(), args.time, settings.invert, settings.blur, rs.x, rs.y, false, par, par, &sampling);

    TransformJob job;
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
    job.numValues = (int)channelNames.size();
    job.alphaIndex = alphaIndex;
    job.filter = settings.filter;

    // Every pixel uses the same evenly spread positions over the shutter rather than a per-pixel
    // random set: random positions would make each pixel gather a different set of input pixels,
    // multiplying the sample count without improving the flattened result.
    const std::size_t available = sampling.invTransforms.size();
    std::size_t taken = 1;
    if (available > 1) {
        const double quality = sampling.motionBlur;
        taken = std::min(available, (std::size_t)std::max(Resampler::motionBlurMinSamples(quality), Resampler::motionBlurMaxIterations(quality)));
    }
    double footprint = 1.;
    for (std::size_t k = 0; k < taken; ++k) {
        const std::size_t index = std::min(available - 1, (std::size_t)(((k + 0.5) * available) / taken));
        const Mat3& m = sampling.invTransforms[index];
        job.matrices.push_back(m);
        job.matrixWeights.push_back(sampling.alphas.empty() ? 1. : sampling.alphas[index]);
        footprint = std::max(footprint, std::max(std::hypot(m(0, 0), m(1, 0)), std::hypot(m(0, 1), m(1, 1))));
    }
    if (settings.filter == eFilterBox) {
        job.subsamples = std::max(1, (int)std::ceil((settings.supersampling * footprint) - 1e-9));
    }

    job.rows.reset(new OutputRow[std::max(job.outBounds.height(), 0)]);

    TransformJob* const jobPtr = &job;
    const StatusEnum status = renderDeepTwoPass(args, channelNames, alphaIndex, [jobPtr](int x, int y) -> U32 { return jobPtr->count(x, y); }, [jobPtr](int x, int y, const MutableDeepPixelView& out) { jobPtr->fill(x, y, out); }, true);

    if (job.abortedFlag.load()) {
        return eStatusFailed;
    }

    return status;
} // DeepTransform::renderDeep

NATRON_NAMESPACE_EXIT
