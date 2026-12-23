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

#include "CurveNetTrim.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kTrimPage = "Controls";

// The largest sample index a double numbers exactly.
const double kLargestIndex = 9007199254740992.;

NetworkNodeLayout
trimLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_TRIM;
    layout.label = "Trim";
    layout.description = "Shortens or lengthens curves to an interval, or cuts an interval out of them and joins the "
                         "rest.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetTrim.png";
    layout.category = "Timing";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kTrimPage };
    layout.searchAliases = { "crop", "cut", "clip", "range", "lengthen", "shorten" };
    layout.buildEffect = &CurveNetTrim::BuildEffect;

    const std::string page = kTrimPage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetGenerator::choiceAttribute(kCurveNetTrimParamUnitValues, page, { "absolute", "relativeToStartEnd" },
                                           (int)CurveNetUnitValues::RelativeToStartEnd,
                                           "How Start and End are measured: as times from frame 0, or Start from each "
                                           "curve's first sample and End from its last, so that 0 and 0 keep the whole "
                                           "curve."),
        CurveNetGenerator::numberAttribute(kCurveNetTrimParamStart, page, 0., -10., 10.,
                                           "The start of the interval, in Units."),
        CurveNetGenerator::numberAttribute(kCurveNetTrimParamEnd, page, 0., -10., 10.,
                                           "The end of the interval, in Units."),
        CurveNetGenerator::choiceAttribute(kCurveNetTrimParamDiscard, page, { "exterior", "interior" },
                                           (int)CurveNetTrimDiscard::Exterior,
                                           "What is removed: everything outside the interval, which may also lengthen the "
                                           "curves through their extend modes, or the interval itself, joining the parts "
                                           "before and after it."),
        CurveNetOperator::unitsAttribute(page),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 1, 1);
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetTrim::BuildEffect(NodePtr node)
{
    return new CurveNetTrim(node);
}

CurveNetTrim::CurveNetTrim(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetTrim::~CurveNetTrim()
{
}

void
CurveNetTrim::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    const char* const wholeCook[] = {
        kCurveNetTrimParamUnitValues,
        kCurveNetTrimParamStart,
        kCurveNetTrimParamEnd,
        kCurveNetTrimParamDiscard,
        kCurveNetOperatorParamUnits,
    };
    for (const char* attribute : wholeCook) {
        disableAnimation(attribute);
    }
}

CurveNetDemand
CurveNetTrim::inputDemand(const CurveNetDemand& output,
                          int input,
                          const CurveNetDemandContext& context) const
{
    (void)input;
    double unitValuesIndex = 0., unitsIndex = 0., discardIndex = 0., start = 0., end = 0.;
    const std::pair<const char*, double*> wholeCook[] = {
        { kCurveNetTrimParamUnitValues, &unitValuesIndex },
        { kCurveNetTrimParamStart, &start },
        { kCurveNetTrimParamEnd, &end },
        { kCurveNetTrimParamDiscard, &discardIndex },
        { kCurveNetOperatorParamUnits, &unitsIndex },
    };
    for (const std::pair<const char*, double*>& read : wholeCook) {
        if (!readValue(read.first, read.second, nullptr) || !std::isfinite(*read.second)) {
            return CurveNetOperator::withInterval(output, context);
        }
    }
    const CurveNetDemand projectRange = context.projectRange();
    if (std::clamp((int)discardIndex, 0, (int)CurveNetTrimDiscard::Interior) == (int)CurveNetTrimDiscard::Interior) {
        return CurveNetOperator::withInterval(output, context);
    }
    const bool relative = CurveNetOperator::unitValuesFromChoice(unitValuesIndex) == CurveNetUnitValues::RelativeToStartEnd;
    const CurveNetUnits units = CurveNetOperator::unitsFromChoice(unitsIndex);
    // The kept piece is read whatever is asked of the output, as the output has ends of its own.
    CurveNetDemand ret;
    const double rates[] = { context.inputMinimumRate, context.inputMaximumRate };
    for (double rate : rates) {
        if (!(rate > 0.)) {
            continue;
        }
        const double startFrame = (relative ? projectRange.startFrame : 0.) + CurveNetOperator::toFrames(start, units, rate, context.fps);
        const double endFrame = (relative ? projectRange.endFrame + context.fps / rate : 0.) + CurveNetOperator::toFrames(end, units, rate, context.fps);
        ret = ret.united(CurveNetDemand::frames(startFrame, std::max(startFrame, endFrame)).widened(context.fps / rate, context.fps / rate));
    }

    return ret;
}

bool
CurveNetTrim::cook(const CurveNetCookContext& context,
                   CurveNetSampleSet* out,
                   std::string* error)
{
    std::string scope;
    if (!readText(kCurveNetOperatorParamScope, &scope, error)) {
        return false;
    }
    double unitValuesIndex = 0., unitsIndex = 0., discardIndex = 0., start = 0., end = 0.;
    const std::pair<const char*, double*> wholeCook[] = {
        { kCurveNetTrimParamUnitValues, &unitValuesIndex },
        { kCurveNetTrimParamStart, &start },
        { kCurveNetTrimParamEnd, &end },
        { kCurveNetTrimParamDiscard, &discardIndex },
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
    const bool relative = CurveNetOperator::unitValuesFromChoice(unitValuesIndex) == CurveNetUnitValues::RelativeToStartEnd;
    const bool interior = std::clamp((int)discardIndex, 0, (int)CurveNetTrimDiscard::Interior) == (int)CurveNetTrimDiscard::Interior;
    const CurveNetUnits units = CurveNetOperator::unitsFromChoice(unitsIndex);
    const CurveNetCookSettings& settings = context.settings();
    // Cutting a piece out joins the frames on either side, so the curve needs ends of its own.
    CurveNetSampleSetConstPtr source = context.input(0);
    if (interior && !CurveNetOperator::boundedInput(context, context.input(0), &source, error)) {
        return false;
    }

    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* outCurve, std::string* curveError) {
        const std::size_t n = in.sampleCount();
        if (n == 0) {
            return true;
        }
        outCurve->unbounded = false;
        const double startFrame = (relative ? CurveNetOperator::intervalStart(in, settings) : 0.) + CurveNetOperator::toFrames(start, units, in);
        const double endFrame = (relative ? CurveNetOperator::intervalEnd(in, settings) : 0.) + CurveNetOperator::toFrames(end, units, in);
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

        std::vector<double>& y = outCurve->samples;
        if (!interior) {
            const std::size_t count = (std::size_t)(last - first) + 1;
            y.assign(count, 0.);
            for (std::size_t k = 0; k < count; ++k) {
                if ((k % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                    return false;
                }
                y[k] = in.sampleAtIndex(first + (double)k);
            }
            outCurve->startFrame = in.frameAtIndex(first);

            return true;
        }

        const double lastIndex = (double)(n - 1);
        if ((last < 0.) || (first > lastIndex)) {
            return true;
        }
        const std::size_t cutFirst = (first > 0.) ? (std::size_t)first : 0;
        const std::size_t cutLast = (last < lastIndex) ? (std::size_t)last : n - 1;
        const std::vector<double>& x = in.samples();
        y.clear();
        y.reserve(n - (cutLast - cutFirst + 1));
        y.insert(y.end(), x.begin(), x.begin() + cutFirst);
        y.insert(y.end(), x.begin() + cutLast + 1, x.end());
        if ((cutFirst == 0) && (cutLast + 1 < n)) {
            outCurve->startFrame = in.frameAtIndex((double)(cutLast + 1));
        }

        return !context.isCancelled();
    };

    return CurveNetOperator::cookScopedCurves(context, source, scope, fn, out, error);
}

void
registerCurveNetTrimPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(trimLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
