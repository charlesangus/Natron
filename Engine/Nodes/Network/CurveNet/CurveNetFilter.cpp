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

#include "CurveNetFilter.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kFilterPage = "Controls";

NetworkNodeLayout
filterLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_FILTER;
    layout.label = "Filter";
    layout.description = "Smooths curves with a Gaussian or box kernel, finds or sharpens their edges, or removes "
                         "single-sample spikes.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetFilter.png";
    layout.category = "Filters";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kFilterPage };
    layout.searchAliases = { "smooth", "blur", "gaussian", "box", "sharpen", "edge", "despike", "median", "denoise" };
    layout.buildEffect = &CurveNetFilter::BuildEffect;

    const std::string page = kFilterPage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetGenerator::choiceAttribute(kCurveNetFilterParamType, page,
                                           { "gaussian", "leftHalfGaussian", "box", "leftHalfBox", "edgeDetect", "sharpen", "despike" },
                                           (int)CurveNetFilterType::Gaussian,
                                           "The filter. The left halves use only the current and earlier samples, so the "
                                           "result never anticipates the curve. Edge Detect keeps what a Gaussian removes, "
                                           "Sharpen adds it back on top, and Despike replaces lone samples that stand out "
                                           "from their neighbours' median."),
        CurveNetGenerator::numberAttribute(kCurveNetFilterParamEffect, page, 1., 0., 1.,
                                           "How much of the filter is applied: 0 leaves the curves as they are, 1 applies "
                                           "it fully."),
        CurveNetGenerator::numberAttribute(kCurveNetFilterParamFilterWidth, page, 0.1, 0., 1.,
                                           "The width of the filter in Units. A Gaussian of this width spans six standard "
                                           "deviations."),
        CurveNetGenerator::numberAttribute(kCurveNetFilterParamSpikeTolerance, page, 0.1, 0., 1.,
                                           "With Despike, how far a sample may lie from the median of its neighbours "
                                           "before it is replaced by that median."),
        CurveNetOperator::integerAttribute(kCurveNetFilterParamPasses, page, 1, 1, 10,
                                           "How many times the filter is applied in a row, each pass filtering the "
                                           "previous result."),
        CurveNetOperator::unitsAttribute(page),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 1, 1);
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

// Normalised weights for taps -radius to radius, or -radius to 0 for a left half.
std::vector<double>
kernelWeights(CurveNetFilterType type,
              double widthInSamples,
              std::size_t radius)
{
    const bool gaussian = (type == CurveNetFilterType::Gaussian) || (type == CurveNetFilterType::LeftHalfGaussian)
        || (type == CurveNetFilterType::EdgeDetect) || (type == CurveNetFilterType::Sharpen);
    const bool leftHalf = (type == CurveNetFilterType::LeftHalfGaussian) || (type == CurveNetFilterType::LeftHalfBox);
    const double sigma = widthInSamples / 6.;
    std::vector<double> weights(leftHalf ? radius + 1 : 2 * radius + 1, 1.);
    double sum = 0.;

    for (std::size_t k = 0; k < weights.size(); ++k) {
        const double j = (double)k - (double)radius;
        if (gaussian && (j != 0.)) {
            weights[k] = std::exp(-(j * j) / (2. * sigma * sigma));
        }
        sum += weights[k];
    }
    for (double& weight : weights) {
        weight /= sum;
    }

    return weights;
}

/*
 * x with radius samples on each side read from a curve holding x under the timing, interpolation,
 * extend modes and default value of resolved; padded[k] is sample k - radius.
 */
bool
padWithExtend(const CurveNetDescription& resolved,
              const std::vector<double>& x,
              std::size_t radius,
              std::vector<double>* padded,
              std::string* error)
{
    const std::size_t n = x.size();

    padded->assign(n + 2 * radius, 0.);
    std::copy(x.begin(), x.end(), padded->begin() + radius);
    if (radius == 0) {
        return true;
    }

    CurveNetDescription description;
    description.name = resolved.name;
    description.startFrame = resolved.startFrame;
    description.sampleRate = resolved.sampleRate;
    description.fps = resolved.fps;
    description.interpolation = resolved.interpolation;
    description.extendLeft = resolved.extendLeft;
    description.extendRight = resolved.extendRight;
    description.defaultValue = resolved.defaultValue;
    description.samples = x;
    CurveNetSampleSet holder;
    if (!holder.addCurve(std::move(description), error)) {
        return false;
    }
    const CurveNetSampleSet::SampledCurve& curve = holder.curve(0);
    for (std::size_t k = 0; k < radius; ++k) {
        (*padded)[k] = curve.sampleAtIndex((double)k - (double)radius);
        (*padded)[n + radius + k] = curve.sampleAtIndex((double)(n + k));
    }

    return true;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetFilter::BuildEffect(NodePtr node)
{
    return new CurveNetFilter(node);
}

CurveNetFilter::CurveNetFilter(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetFilter::~CurveNetFilter()
{
}

void
CurveNetFilter::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetFilterParamType);
    disableAnimation(kCurveNetFilterParamFilterWidth);
    disableAnimation(kCurveNetFilterParamPasses);
    disableAnimation(kCurveNetOperatorParamUnits);
    refreshFilterEnabled();
}

void
CurveNetFilter::onKnobsLoaded()
{
    CurveNetNode::onKnobsLoaded();
    refreshFilterEnabled();
}

bool
CurveNetFilter::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec view,
                            double time,
                            bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if (k == getAttributeKnob(kCurveNetFilterParamType).get()) {
        refreshFilterEnabled();

        return true;
    }

    return handled;
}

void
CurveNetFilter::refreshFilterEnabled()
{
    double value = 0.;

    if (readValue(kCurveNetFilterParamType, &value, nullptr)) {
        setAttributeEnabled(kCurveNetFilterParamSpikeTolerance, (int)value == (int)CurveNetFilterType::Despike);
    }
}

CurveNetDemand
CurveNetFilter::inputDemand(const CurveNetDemand& output,
                            int input,
                            const CurveNetDemandContext& context) const
{
    (void)input;
    double typeIndex = 0., width = 0., passesValue = 1., unitsIndex = 0.;
    if (!readValue(kCurveNetFilterParamType, &typeIndex, nullptr) || !readValue(kCurveNetFilterParamFilterWidth, &width, nullptr)
        || !readValue(kCurveNetFilterParamPasses, &passesValue, nullptr) || !readValue(kCurveNetOperatorParamUnits, &unitsIndex, nullptr)
        || !std::isfinite(width) || (width < 0.) || !(context.inputMinimumRate > 0.)) {
        return output;
    }
    const CurveNetUnits units = CurveNetOperator::unitsFromChoice(unitsIndex);
    // A width in time is the most samples on the slowest curve; in samples it is the most frames.
    const double w = std::max(CurveNetOperator::toSamples(width, units, context.inputMinimumRate, context.fps),
                              CurveNetOperator::toSamples(width, units, context.inputMaximumRate, context.fps));
    if (!std::isfinite(w)) {
        return output;
    }
    // Each pass reads its radius of samples on either side, and one more covers where the ends of
    // what is asked lie between samples.
    const double radius = std::max(1., std::ceil(w / 2.));
    const double frames = context.framesOfSamples(1. + radius * (double)std::max(1, (int)passesValue));

    return output.widened(frames, frames);
}

bool
CurveNetFilter::cook(const CurveNetCookContext& context,
                     CurveNetSampleSet* out,
                     std::string* error)
{
    std::string scope;
    double typeIndex = 0., width = 0., passesValue = 1., unitsIndex = 0.;
    if (!readText(kCurveNetOperatorParamScope, &scope, error) || !readValue(kCurveNetFilterParamType, &typeIndex, error)
        || !readValue(kCurveNetFilterParamFilterWidth, &width, error) || !readValue(kCurveNetFilterParamPasses, &passesValue, error)
        || !readValue(kCurveNetOperatorParamUnits, &unitsIndex, error)) {
        return false;
    }
    if (!std::isfinite(width) || (width < 0.)) {
        *error = "The filter width must be 0 or more";

        return false;
    }
    const CurveNetFilterType type = (CurveNetFilterType)std::clamp((int)typeIndex, 0, (int)CurveNetFilterType::Despike);
    const int passes = std::max(1, (int)passesValue);
    const CurveNetUnits units = CurveNetOperator::unitsFromChoice(unitsIndex);

    const CurveNetSampleSetConstPtr input = context.input(0);
    CurveNetOperator::CurveKnobValues effect, spikeTolerance;
    const std::pair<const char*, CurveNetOperator::CurveKnobValues*> reads[] = {
        { kCurveNetFilterParamEffect, &effect },
        { kCurveNetFilterParamSpikeTolerance, &spikeTolerance },
    };
    for (const std::pair<const char*, CurveNetOperator::CurveKnobValues*>& read : reads) {
        const KnobIPtr knob = getAttributeKnob(read.first);
        const CurveNetOperator::KnobRead sample = [&knob](const CurveNetCookContext& curveContext, CurveNetKnobValues* values, std::string* readError) {
            return CurveNetNode::sampleKnob(curveContext, knob, 0, values, readError);
        };
        if (!CurveNetOperator::sampleOverCurves(context, input, scope, sample, read.second, error)) {
            return false;
        }
    }

    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* outCurve, std::string* curveError) {
        std::vector<double>& y = outCurve->samples;
        const std::size_t n = y.size();
        if (n == 0) {
            return true;
        }
        const double w = CurveNetOperator::toSamples(width, units, in);
        if (!std::isfinite(w)) {
            *curveError = "The filter width of the curve " + in.name() + " is too large for a number";

            return false;
        }
        const bool despike = type == CurveNetFilterType::Despike;
        const bool box = (type == CurveNetFilterType::Box) || (type == CurveNetFilterType::LeftHalfBox);
        const std::size_t radius = despike ? (std::size_t)std::max(1., std::floor(w / 2.))
            : box                          ? (std::size_t)std::floor(w / 2.)
                                           : (std::size_t)std::ceil(w / 2.);
        const std::vector<double> weights = despike ? std::vector<double>() : kernelWeights(type, w, radius);
        const CurveNetKnobValues& effects = effect.of(in.name());
        const CurveNetKnobValues& tolerances = spikeTolerance.of(in.name());

        std::vector<double> x, padded, window;
        for (int pass = 0; pass < passes; ++pass) {
            x = y;
            if (!padWithExtend(*outCurve, x, radius, &padded, curveError)) {
                return false;
            }
            for (std::size_t i = 0; i < n; ++i) {
                if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                    return false;
                }
                const double* centre = &padded[i + radius];
                double filtered = x[i];
                if (despike) {
                    window.assign(centre - radius, centre + radius + 1);
                    std::nth_element(window.begin(), window.begin() + radius, window.end());
                    const double median = window[radius];
                    if (std::abs(x[i] - median) > tolerances[i]) {
                        filtered = median;
                    }
                } else {
                    double sum = 0.;
                    for (std::size_t k = 0; k < weights.size(); ++k) {
                        sum += weights[k] * centre[(std::ptrdiff_t)k - (std::ptrdiff_t)radius];
                    }
                    if (type == CurveNetFilterType::EdgeDetect) {
                        filtered = x[i] - sum;
                    } else if (type == CurveNetFilterType::Sharpen) {
                        filtered = x[i] + (x[i] - sum);
                    } else {
                        filtered = sum;
                    }
                }
                y[i] = x[i] + effects[i] * (filtered - x[i]);
            }
        }
        for (const double value : y) {
            if (!std::isfinite(value)) {
                *curveError = "The filtered curve " + in.name() + " holds a value too large for a number";

                return false;
            }
        }

        return true;
    };

    return CurveNetOperator::cookScopedCurves(context, input, scope, fn, out, error);
}

void
registerCurveNetFilterPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(filterLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
