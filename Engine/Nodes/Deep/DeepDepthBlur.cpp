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

#include "DeepDepthBlur.h"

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
#include "Engine/RectD.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

namespace {
const float kNegligibleAlpha = 1e-6f;

// The alpha that, composited w-weighted, leaves the same transmittance as alpha: the
// sub-samples' transmittances (1 - a)^w multiply back to the sample's own when the w sum to 1.
float
subSampleAlpha(float alpha,
               float weight)
{
    return (float)(1. - std::pow(1. - (double)alpha, (double)weight));
}

struct SubSample {
    float zFront;
    float zBack;
    U64 source;
    float alpha;
    float scale;
    bool copy;
};

struct DepthRange {
    const float* z;
    const float* zback;
    U64 offset;
    U32 count;
};
} // anonymous namespace

std::vector<float>
DeepDepthBlur::falloffWeights(int numSamples,
                              FalloffEnum falloff)
{
    const int n = std::max(1, numSamples);
    std::vector<float> weights((std::size_t)n, 1.f);

    if (n == 1) {
        return weights;
    }
    float sum = 0.f;
    for (int i = 0; i < n; ++i) {
        const float t = -1.f + 2.f * (float)i / (float)(n - 1);
        float w = 0.f;
        switch (falloff) {
        case eFalloffGaussian: {
            const float x = t * 3.f;
            w = std::exp(-0.5f * x * x);
            break;
        }
        case eFalloffSmoothstep: {
            const float u = 1.f - std::fabs(t);
            w = 3.f * u * u - 2.f * u * u * u;
            break;
        }
        case eFalloffExponential:
            w = std::exp(-3.f * std::fabs(t));
            break;
        case eFalloffLinear:
        default:
            w = 1.f - std::fabs(t);
            break;
        }
        weights[(std::size_t)i] = w;
        sum += w;
    }
    for (int i = 0; i < n; ++i) {
        weights[(std::size_t)i] = (sum > 0.f) ? weights[(std::size_t)i] / sum : 1.f / (float)n;
    }

    return weights;
} // DeepDepthBlur::falloffWeights

void
DeepDepthBlur::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobDoublePtr spread = createKnob<KnobDouble>(tr("Spread"));
    spread->setName(kDeepDepthBlurParamSpread);
    spread->setDefaultValue(1.);
    spread->setMinimum(0.);
    spread->setMaximum(std::numeric_limits<double>::max());
    spread->setDisplayMinimum(0.);
    spread->setDisplayMaximum(1000.);
    spread->setHintToolTip(tr("The depth range, in scene units, each sample is spread over. 0 passes the input "
                              "through."));
    page->addKnob(spread);
    _spread = spread;

    KnobIntPtr numSamples = createKnob<KnobInt>(tr("Num Samples"));
    numSamples->setName(kDeepDepthBlurParamNumSamples);
    numSamples->setDefaultValue(5);
    numSamples->setMinimum(1);
    numSamples->setMaximum(std::numeric_limits<int>::max());
    numSamples->setDisplayMinimum(1);
    numSamples->setDisplayMaximum(64);
    numSamples->setHintToolTip(tr("How many sub-samples each sample is split into. More give a smoother spread "
                                  "along depth. 1 passes the input through."));
    page->addKnob(numSamples);
    _numSamples = numSamples;

    KnobChoicePtr falloff = createKnob<KnobChoice>(tr("Falloff"));
    falloff->setName(kDeepDepthBlurParamFalloff);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("linear", tr("Linear").toStdString(),
                                       tr("A triangle, peaking at the centre.").toStdString()));
        options.push_back(ChoiceOption("gaussian", tr("Gaussian").toStdString(),
                                       tr("A bell curve with smooth tails.").toStdString()));
        options.push_back(ChoiceOption("smoothstep", tr("Smoothstep").toStdString(),
                                       tr("A smoothstep from the ends to the centre.").toStdString()));
        options.push_back(ChoiceOption("exponential", tr("Exponential").toStdString(),
                                       tr("A sharp peak at the centre, decaying fast.").toStdString()));
        falloff->populateChoices(options);
    }
    falloff->setDefaultValue((int)eFalloffLinear);
    falloff->setHintToolTip(tr("How a sample's alpha is shared among its sub-samples, front to back."));
    page->addKnob(falloff);
    _falloff = falloff;

    KnobChoicePtr sampleType = createKnob<KnobChoice>(tr("Sample Type"));
    sampleType->setName(kDeepDepthBlurParamSampleType);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("volumetric", tr("Volumetric").toStdString(),
                                       tr("Each sub-sample fills its share of the range, adjacent to the next.").toStdString()));
        options.push_back(ChoiceOption("flat", tr("Flat").toStdString(),
                                       tr("Each sub-sample is a point at the centre of its share, front and back depths "
                                          "equal.")
                                           .toStdString()));
        sampleType->populateChoices(options);
    }
    sampleType->setDefaultValue((int)eSampleTypeVolumetric);
    sampleType->setHintToolTip(tr("Whether the sub-samples are volumes or points."));
    page->addKnob(sampleType);
    _sampleType = sampleType;
} // DeepDepthBlur::initializeKnobs

StatusEnum
DeepDepthBlur::getRegionOfDefinition(U64 /*hash*/,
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

    return input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, rod, &isProjectFormat);
}

StatusEnum
DeepDepthBlur::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr input = getInput(0) ? args.getInputDeepImage(0) : DeepImagePtr();

    if (!input) {
        setPersistentMessage(eMessageTypeError, tr("No deep data to blur: nothing is connected to Source.").toStdString());

        return eStatusFailed;
    }
    clearPersistentMessage(false);

    const KnobDoublePtr spreadKnob = _spread.lock();
    const KnobIntPtr numSamplesKnob = _numSamples.lock();
    const KnobChoicePtr falloffKnob = _falloff.lock();
    const KnobChoicePtr sampleTypeKnob = _sampleType.lock();
    const double spread = std::max(0., spreadKnob ? spreadKnob->getValueAtTime(args.time) : 1.);
    const int numSamples = std::max(1, numSamplesKnob ? numSamplesKnob->getValueAtTime(args.time) : 5);
    const FalloffEnum falloff = (FalloffEnum)(falloffKnob ? falloffKnob->getValueAtTime(args.time) : 0);
    const bool flat = sampleTypeKnob && (sampleTypeKnob->getValueAtTime(args.time) == (int)eSampleTypeFlat);

    // Without alpha every sample reads as transparent, which is left as it is.
    if ((spread < 1e-6) || (numSamples <= 1) || !input->hasChannel("A")) {
        return renderDeepReshapingChannels(args, input, std::vector<std::string>(), std::vector<std::string>());
    }

    std::vector<std::string> channelNames;
    int alphaChannelIndex = 0;
    for (std::map<std::string, DeepChannelBuffer>::const_iterator it = input->getChannels().begin(); it != input->getChannels().end(); ++it) {
        if ((it->first == "Z") || (it->first == "ZBack")) {
            continue;
        }
        if (it->first == "A") {
            alphaChannelIndex = (int)channelNames.size();
        }
        channelNames.push_back(it->first);
    }
    const DeepChannelBuffer* zBuffer = input->getChannel("Z");
    const DeepChannelBuffer* zBackBuffer = input->getChannel("ZBack");
    const float* const z = zBuffer ? zBuffer->data() : nullptr;
    const float* const zback = zBackBuffer ? zBackBuffer->data() : nullptr;
    std::vector<const float*> channels(channelNames.size());
    for (std::size_t c = 0; c < channelNames.size(); ++c) {
        const DeepChannelBuffer* buffer = input->getChannel(channelNames[c]);
        channels[c] = buffer ? buffer->data() : nullptr;
    }
    const float* const alpha = channels[(std::size_t)alphaChannelIndex];

    const RectI inputBounds = input->getBounds();
    const SampleTable& table = input->getSampleTable();
    const auto pixelIndex = [](const RectI& bounds, int x, int y) -> std::ptrdiff_t {
        if (!bounds.contains(x, y)) {
            return -1;
        }

        return ((std::ptrdiff_t)(y - bounds.y1) * (std::ptrdiff_t)bounds.width()) + (std::ptrdiff_t)(x - bounds.x1);
    };

    const DeepImagePtr ref = getInput(1) ? args.getInputDeepImage(1) : DeepImagePtr();
    const DeepChannelBuffer* refZBuffer = ref ? ref->getChannel("Z") : nullptr;
    const DeepChannelBuffer* refZBackBuffer = ref ? ref->getChannel("ZBack") : nullptr;
    const float* const refZ = refZBuffer ? refZBuffer->data() : nullptr;
    const float* const refZBack = refZBackBuffer ? refZBackBuffer->data() : nullptr;
    const RectI refBounds = ref ? ref->getBounds() : RectI();
    const auto refRange = [&ref, refZ, refZBack, refBounds, pixelIndex](int x, int y) -> DepthRange {
        DepthRange range = { refZ, refZBack, 0, 0 };
        const std::ptrdiff_t index = (ref && refZ) ? pixelIndex(refBounds, x, y) : -1;
        if (index >= 0) {
            range.offset = ref->getSampleTable().getOffset((std::size_t)index);
            range.count = ref->getSampleTable().getCount((std::size_t)index);
        }

        return range;
    };
    const double halfSpread = spread * 0.5;
    // A pixel where Ref has no sample gates nothing: only Ref's samples there restrict the blur.
    const auto blurs = [halfSpread](const DepthRange& range, float front, float back) -> bool {
        if (range.count == 0) {
            return true;
        }
        for (U32 b = 0; b < range.count; ++b) {
            const float refFront = range.z[range.offset + b];
            const float refBack = range.zback ? range.zback[range.offset + b] : refFront;
            if ((((double)back + halfSpread) >= (double)refFront) && (((double)front - halfSpread) <= (double)refBack)) {
                return true;
            }
        }

        return false;
    };

    const std::vector<float> weights = falloffWeights(numSamples, falloff);
    // In double, converted on the way out: a spread near the float range would overflow the
    // sums, which debug builds trap on render threads.
    const double step = spread / (double)numSamples;
    const double halfStep = step * 0.5;

    const auto countSamples = [pixelIndex, inputBounds, &table, z, zback, alpha, refRange, blurs, &weights](int x, int y) -> U32 {
        const std::ptrdiff_t index = pixelIndex(inputBounds, x, y);
        if (index < 0) {
            return 0;
        }
        const U32 count = table.getCount((std::size_t)index);
        const U64 offset = table.getOffset((std::size_t)index);
        const DepthRange range = refRange(x, y);
        U32 out = 0;
        for (U32 s = 0; s < count; ++s) {
            const float front = z ? z[offset + s] : 0.f;
            const float back = zback ? zback[offset + s] : front;
            const float a = alpha[offset + s];
            if (!blurs(range, front, back) || (a < kNegligibleAlpha)) {
                ++out;
                continue;
            }
            for (std::size_t i = 0; i < weights.size(); ++i) {
                if (subSampleAlpha(a, weights[i]) >= kNegligibleAlpha) {
                    ++out;
                }
            }
        }

        return out;
    };

    const auto fillSamples = [pixelIndex, inputBounds, &table, z, zback, alpha, &channels, refRange, blurs, &weights, halfSpread, step,
                              halfStep, flat](int x, int y, const MutableDeepPixelView& out) {
        const std::ptrdiff_t index = pixelIndex(inputBounds, x, y);
        if (index < 0) {
            return;
        }
        const U32 count = table.getCount((std::size_t)index);
        const U64 offset = table.getOffset((std::size_t)index);
        const DepthRange range = refRange(x, y);
        thread_local std::vector<SubSample> subSamples;
        subSamples.clear();
        for (U32 s = 0; s < count; ++s) {
            const U64 source = offset + s;
            const float front = z ? z[source] : 0.f;
            const float back = zback ? zback[source] : front;
            const float a = alpha[source];
            if (!blurs(range, front, back) || (a < kNegligibleAlpha)) {
                const SubSample copy = { front, back, source, a, 1.f, true };
                subSamples.push_back(copy);
                continue;
            }
            const double baseZ = (double)front - halfSpread + halfStep;
            for (std::size_t i = 0; i < weights.size(); ++i) {
                const float subAlpha = subSampleAlpha(a, weights[i]);
                if (subAlpha < kNegligibleAlpha) {
                    continue;
                }
                const double centre = baseZ + (double)i * step;
                const SubSample sub = { knobValueAsFloat(flat ? centre : centre - halfStep), knobValueAsFloat(flat ? centre : centre + halfStep),
                                        source, subAlpha, subAlpha / a, false };
                subSamples.push_back(sub);
            }
        }
        std::stable_sort(subSamples.begin(), subSamples.end(), [](const SubSample& l, const SubSample& r) {
            return l.zFront < r.zFront;
        });
        const int n = std::min(out.numSamples, (int)subSamples.size());
        for (int k = 0; k < n; ++k) {
            const SubSample& sub = subSamples[(std::size_t)k];
            out.z[k] = sub.zFront;
            out.zback[k] = ((k + 1) < n) ? std::min(sub.zBack, subSamples[(std::size_t)(k + 1)].zFront) : sub.zBack;
            for (int c = 0; c < out.numChannels; ++c) {
                const float* const source = channels[(std::size_t)c];
                const float value = source ? source[sub.source] : 0.f;
                if (sub.copy) {
                    out.channels[c][k] = value;
                } else {
                    out.channels[c][k] = (c == out.alphaChannelIndex) ? sub.alpha : value * sub.scale;
                }
            }
        }
    };

    return renderDeepTwoPass(args, channelNames, alphaChannelIndex, countSamples, fillSamples, false);
} // DeepDepthBlur::renderDeep

NATRON_NAMESPACE_EXIT
