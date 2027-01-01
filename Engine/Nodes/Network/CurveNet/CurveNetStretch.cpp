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

#include "CurveNetStretch.h"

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

const char* const kStretchPage = "Controls";

// The largest sample index a double numbers exactly.
const double kLargestIndex = 9007199254740992.;

NetworkNodeLayout
stretchLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_STRETCH;
    layout.label = "Stretch";
    layout.description = "Fits the whole of each curve into a new interval, keeping its shape and sample rate.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetStretch.png";
    layout.category = "Timing";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kStretchPage };
    layout.searchAliases = { "scale", "speed", "retime", "reverse", "compress", "lengthen" };
    layout.buildEffect = &CurveNetStretch::BuildEffect;

    const std::string page = kStretchPage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetResampling::methodAttribute(page),
        CurveNetGenerator::choiceAttribute(kCurveNetStretchParamUnitValues, page, { "absolute", "relativeToStartEnd" },
                                           (int)CurveNetUnitValues::RelativeToStartEnd,
                                           "How Start and End are measured: as times from frame 0, or Start from each "
                                           "curve's first sample and End from its last, so that 0 and 0 keep the whole "
                                           "curve."),
        CurveNetGenerator::numberAttribute(kCurveNetStretchParamStart, page, 0., -10., 10.,
                                           "The start of the new interval, in Units."),
        CurveNetGenerator::numberAttribute(kCurveNetStretchParamEnd, page, 0., -10., 10.,
                                           "The end of the new interval, in Units."),
        CurveNetGenerator::numberAttribute(kCurveNetStretchParamLengthScale, page, 1., 0., 4.,
                                           "Scales the length of the new interval, keeping its start: 2 doubles it, 0.5 "
                                           "halves it. At least 0."),
        CurveNetOperator::switchAttribute(kCurveNetStretchParamReverseInterval, page, false,
                                          "Reverses the curves so that they play backwards."),
        CurveNetOperator::unitsAttribute(page),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 1, 1);
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetStretch::BuildEffect(NodePtr node)
{
    return new CurveNetStretch(node);
}

CurveNetStretch::CurveNetStretch(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetStretch::~CurveNetStretch()
{
}

void
CurveNetStretch::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    const char* const wholeCook[] = {
        kCurveNetResamplingParamMethod,
        kCurveNetStretchParamUnitValues,
        kCurveNetStretchParamStart,
        kCurveNetStretchParamEnd,
        kCurveNetStretchParamLengthScale,
        kCurveNetStretchParamReverseInterval,
        kCurveNetOperatorParamUnits,
    };
    for (const char* attribute : wholeCook) {
        disableAnimation(attribute);
    }
}

CurveNetDemand
CurveNetStretch::inputDemand(const CurveNetDemand& output,
                             int input,
                             const CurveNetDemandContext& context) const
{
    (void)input;

    return CurveNetOperator::withInterval(output, context);
}

bool
CurveNetStretch::cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error)
{
    std::string scope;
    if (!readText(kCurveNetOperatorParamScope, &scope, error)) {
        return false;
    }
    double methodIndex = 0., unitValuesIndex = 0., start = 0., end = 0., lengthScale = 1., reverseValue = 0., unitsIndex = 0.;
    const std::pair<const char*, double*> wholeCook[] = {
        { kCurveNetResamplingParamMethod, &methodIndex },
        { kCurveNetStretchParamUnitValues, &unitValuesIndex },
        { kCurveNetStretchParamStart, &start },
        { kCurveNetStretchParamEnd, &end },
        { kCurveNetStretchParamLengthScale, &lengthScale },
        { kCurveNetStretchParamReverseInterval, &reverseValue },
        { kCurveNetOperatorParamUnits, &unitsIndex },
    };
    for (const std::pair<const char*, double*>& read : wholeCook) {
        if (!readValue(read.first, read.second, error)) {
            return false;
        }
    }
    if (!std::isfinite(start) || !std::isfinite(end)) {
        *error = "Start and End must be numbers";

        return false;
    }
    if (!(lengthScale >= 0.) || !std::isfinite(lengthScale)) {
        *error = "Length Scale must be a number of at least 0";

        return false;
    }
    const CurveNetResampleMethod method = CurveNetResampling::methodFromChoice(methodIndex);
    const bool relative = CurveNetOperator::unitValuesFromChoice(unitValuesIndex) == CurveNetUnitValues::RelativeToStartEnd;
    const bool reverse = reverseValue != 0.;
    const CurveNetUnits units = CurveNetOperator::unitsFromChoice(unitsIndex);
    const std::function<bool()> cancelled = [&context]() { return context.isCancelled(); };

    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* outCurve, std::string* curveError) {
        if (in.sampleCount() == 0) {
            return true;
        }
        const double startFrame = (relative ? in.startFrame() : 0.) + CurveNetOperator::toFrames(start, units, in);
        const double endFrame = (relative ? in.endFrame() : 0.) + CurveNetOperator::toFrames(end, units, in);
        const double first = std::round(in.indexAtFrame(startFrame));
        const double last = std::round(in.indexAtFrame(endFrame));
        if (!(std::abs(first) <= kLargestIndex) || !(std::abs(last) <= kLargestIndex) || !(last - first < kLargestIndex)) {
            *curveError = "The interval of the curve " + in.name() + " is too long";

            return false;
        }
        if (last < first) {
            *curveError = "End is before Start on the curve " + in.name();

            return false;
        }
        const double steps = std::round((last - first) * lengthScale);
        if (!(steps < kLargestIndex)) {
            *curveError = "The interval of the curve " + in.name() + " is too long";

            return false;
        }

        if (!CurveNetResampling::resample(in.samples(), (std::size_t)steps + 1, method, 0., cancelled, &outCurve->samples)) {
            return false;
        }
        if (reverse) {
            std::reverse(outCurve->samples.begin(), outCurve->samples.end());
        }
        outCurve->startFrame = in.frameAtIndex(first);

        return true;
    };

    // The interval of an unbounded curve, the project range, is what is stretched.
    CurveNetSampleSetConstPtr source;
    if (!CurveNetOperator::boundedInput(context, context.input(0), &source, error)) {
        return false;
    }

    return CurveNetOperator::cookScopedCurves(context, source, scope, fn, out, error);
}

void
registerCurveNetStretchPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(stretchLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
