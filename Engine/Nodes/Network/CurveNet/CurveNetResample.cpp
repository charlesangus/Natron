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

#include "CurveNetResample.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetResampling.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kResamplePage = "Controls";

// The largest sample index a double numbers exactly.
const double kLargestIndex = 9007199254740992.;

NetworkNodeLayout
resampleLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_RESAMPLE;
    layout.label = "Resample";
    layout.description = "Makes the samples of curves anew at a new sample rate, over a new interval, or both.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetResample.png";
    layout.category = "Timing";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kResamplePage };
    layout.searchAliases = { "rate", "sample rate", "upsample", "downsample", "retime", "stretch" };
    layout.buildEffect = &CurveNetResample::BuildEffect;

    const std::string page = kResamplePage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetGenerator::choiceAttribute(kCurveNetResampleParamMethod, page,
                                           { "sameRateNewInterval", "newRateSameTimeRange", "newRateSameIndexRange", "newRateNewInterval" },
                                           (int)CurveNetResampleKind::NewRateSameTimeRange,
                                           "What changes: the interval at the same rate, as Stretch does; the rate over the "
                                           "same time; the rate with the same samples, which changes the time they cover; or "
                                           "both the rate and the interval."),
        CurveNetGenerator::numberAttribute(kCurveNetResampleParamSampleRate, page, 24., 1., 240.,
                                           "The new number of samples per second, for the New Rate methods. Above 0."),
        CurveNetGenerator::choiceAttribute(kCurveNetResampleParamUnitValues, page, { "absolute", "relativeToStartEnd" },
                                           (int)CurveNetUnitValues::RelativeToStartEnd,
                                           "How Start and End are measured, for the New Interval methods: as times from "
                                           "frame 0, or Start from each curve's first sample and End from its last, so that "
                                           "0 and 0 keep the whole curve."),
        CurveNetGenerator::numberAttribute(kCurveNetResampleParamStart, page, 0., -10., 10.,
                                           "The start of the new interval, in Units, for the New Interval methods."),
        CurveNetGenerator::numberAttribute(kCurveNetResampleParamEnd, page, 0., -10., 10.,
                                           "The end of the new interval, in Units, for the New Interval methods."),
        CurveNetResampling::methodAttribute(page),
        CurveNetOperator::switchAttribute(kCurveNetResampleParamCorrectForCycles, page, false,
                                          "Treats the values as wrapping every Cycle Length, such as angles, and resamples "
                                          "them the shortest way round: from 350 to 10 degrees through 0, not 180."),
        CurveNetGenerator::numberAttribute(kCurveNetResampleParamCycleLength, page, 360., 0., 720.,
                                           "The range of values after which they wrap, 360 for angles in degrees, when "
                                           "Correct For Cycles is on. Above 0."),
        CurveNetOperator::unitsAttribute(page),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 1, 1);
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetResample::BuildEffect(NodePtr node)
{
    return new CurveNetResample(node);
}

CurveNetResample::CurveNetResample(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetResample::~CurveNetResample()
{
}

void
CurveNetResample::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    const char* const wholeCook[] = {
        kCurveNetResampleParamMethod,
        kCurveNetResampleParamSampleRate,
        kCurveNetResampleParamUnitValues,
        kCurveNetResampleParamStart,
        kCurveNetResampleParamEnd,
        kCurveNetResamplingParamMethod,
        kCurveNetResampleParamCorrectForCycles,
        kCurveNetResampleParamCycleLength,
        kCurveNetOperatorParamUnits,
    };
    for (const char* attribute : wholeCook) {
        disableAnimation(attribute);
    }
}

CurveNetDemand
CurveNetResample::inputDemand(const CurveNetDemand& output,
                              int input,
                              const CurveNetDemandContext& context) const
{
    (void)input;

    return CurveNetOperator::withInterval(output, context);
}

bool
CurveNetResample::cook(const CurveNetCookContext& context,
                       CurveNetSampleSet* out,
                       std::string* error)
{
    std::string scope;
    if (!readText(kCurveNetOperatorParamScope, &scope, error)) {
        return false;
    }
    double kindIndex = 0., rate = 24., unitValuesIndex = 0., start = 0., end = 0., methodIndex = 0., correctValue = 0.,
           cycleLength = 360., unitsIndex = 0.;
    const std::pair<const char*, double*> wholeCook[] = {
        { kCurveNetResampleParamMethod, &kindIndex },
        { kCurveNetResampleParamSampleRate, &rate },
        { kCurveNetResampleParamUnitValues, &unitValuesIndex },
        { kCurveNetResampleParamStart, &start },
        { kCurveNetResampleParamEnd, &end },
        { kCurveNetResamplingParamMethod, &methodIndex },
        { kCurveNetResampleParamCorrectForCycles, &correctValue },
        { kCurveNetResampleParamCycleLength, &cycleLength },
        { kCurveNetOperatorParamUnits, &unitsIndex },
    };
    for (const std::pair<const char*, double*>& read : wholeCook) {
        if (!readValue(read.first, read.second, error)) {
            return false;
        }
    }
    const CurveNetResampleKind kind = (CurveNetResampleKind)std::clamp((int)kindIndex, 0, (int)CurveNetResampleKind::NewRateNewInterval);
    const bool newRate = kind != CurveNetResampleKind::SameRateNewInterval;
    const bool newInterval = (kind == CurveNetResampleKind::SameRateNewInterval) || (kind == CurveNetResampleKind::NewRateNewInterval);
    if (newRate && (!(rate > 0.) || !std::isfinite(rate))) {
        *error = "Sample Rate must be a number above 0";

        return false;
    }
    if (newInterval && (!std::isfinite(start) || !std::isfinite(end))) {
        *error = "Start and End must be numbers";

        return false;
    }
    const bool correct = correctValue != 0.;
    if (correct && (!(cycleLength > 0.) || !std::isfinite(cycleLength))) {
        *error = "Cycle Length must be a number above 0";

        return false;
    }
    const CurveNetResampleMethod method = CurveNetResampling::methodFromChoice(methodIndex);
    const bool relative = CurveNetOperator::unitValuesFromChoice(unitValuesIndex) == CurveNetUnitValues::RelativeToStartEnd;
    const CurveNetUnits units = CurveNetOperator::unitsFromChoice(unitsIndex);
    const std::function<bool()> cancelled = [&context]() { return context.isCancelled(); };

    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* outCurve, std::string* curveError) {
        const double inRate = in.sampleRate();
        double outRate = newRate ? rate : inRate;
        if (newRate && (in.sampleStride() > 1.)) {
            // A wide view's samples stay as far apart as the input's, on the new rate's grid.
            const double stride = std::floor(rate / inRate + 1e-9);
            if (stride >= 2.) {
                outRate = rate / stride;
                outCurve->sampleStride = stride;
            }
        }
        outCurve->sampleRate = outRate;
        const std::size_t n = in.sampleCount();
        if (n == 0) {
            return true;
        }

        double steps = (double)(n - 1);
        if (kind == CurveNetResampleKind::NewRateSameTimeRange) {
            steps = std::round((double)(n - 1) * outRate / inRate);
        } else if (newInterval) {
            const double startFrame = (relative ? in.startFrame() : 0.) + CurveNetOperator::toFrames(start, units, in);
            const double endFrame = (relative ? in.endFrame() : 0.) + CurveNetOperator::toFrames(end, units, in);
            double first = 0., last = 0.;
            if (newRate) {
                first = std::round((startFrame - in.startFrame()) * outRate / in.fps());
                last = std::round((endFrame - in.startFrame()) * outRate / in.fps());
            } else {
                first = std::round(in.indexAtFrame(startFrame));
                last = std::round(in.indexAtFrame(endFrame));
            }
            if (!(std::abs(first) <= kLargestIndex) || !(std::abs(last) <= kLargestIndex) || !(last - first < kLargestIndex)) {
                *curveError = "The interval of the curve " + in.name() + " is too long";

                return false;
            }
            if (last < first) {
                *curveError = "End is before Start on the curve " + in.name();

                return false;
            }
            steps = last - first;
            outCurve->startFrame = newRate ? in.startFrame() + first * in.fps() / outRate : in.frameAtIndex(first);
        }
        if (!(steps < kLargestIndex)) {
            *curveError = "The curve " + in.name() + " would have too many samples";

            return false;
        }

        std::vector<double>& y = outCurve->samples;
        if (!CurveNetResampling::resample(in.samples(), (std::size_t)steps + 1, method, correct ? cycleLength : 0., cancelled, &y)) {
            return false;
        }
        // Constant Area keeps the sum of the samples; the area over time also needs the change in
        // the time each sample stands for.
        if ((method == CurveNetResampleMethod::ConstantArea) && (outRate != inRate)) {
            const double scale = outRate / inRate;
            for (std::size_t k = 0; k < y.size(); ++k) {
                if ((k % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                    return false;
                }
                y[k] *= scale;
            }
        }

        return true;
    };

    // The interval of an unbounded curve, the project range, is what is resampled.
    CurveNetSampleSetConstPtr source;
    if (!CurveNetOperator::boundedInput(context, context.input(0), &source, error)) {
        return false;
    }

    return CurveNetOperator::cookScopedCurves(context, source, scope, fn, out, error);
}

void
registerCurveNetResamplePlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(resampleLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
