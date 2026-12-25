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

#include "CurveNetArea.h"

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

const char* const kAreaPage = "Controls";

NetworkNodeLayout
areaLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_AREA;
    layout.label = "Area";
    layout.description = "Turns curves into the running area under them: a speed into a position, an acceleration into "
                         "a speed. It undoes Slope, up to the constants.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetArea.png";
    layout.category = "Filters";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kAreaPage };
    layout.searchAliases = { "integral", "integrate", "accumulate", "sum", "position" };
    layout.buildEffect = &CurveNetArea::BuildEffect;

    const std::string page = kAreaPage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetGenerator::choiceAttribute(kCurveNetAreaParamOrder, page, { "first", "second", "third" },
                                           (int)CurveNetAreaOrder::First,
                                           "How many times the curves are integrated: once turns a speed into a position, "
                                           "twice an acceleration into a position."),
        CurveNetGenerator::numberAttribute(kCurveNetAreaParamFirstConstant, page, 0., -10., 10.,
                                           "Added to every sample after the first integration, such as a starting "
                                           "position."),
        CurveNetGenerator::numberAttribute(kCurveNetAreaParamSecondConstant, page, 0., -10., 10.,
                                           "Added to every sample after the second integration, when Order is Second or "
                                           "Third."),
        CurveNetGenerator::numberAttribute(kCurveNetAreaParamThirdConstant, page, 0., -10., 10.,
                                           "Added to every sample after the third integration, when Order is Third."),
        CurveNetGenerator::choiceAttribute(kCurveNetAreaParamUnitValues, page, { "absolute", "relativeToStartEnd" },
                                           (int)CurveNetAreaUnitValues::RelativeToStartEnd,
                                           "How Start and End are measured: as times from frame 0, or Start from each "
                                           "curve's first sample and End from its last, so that 0 and 0 cover the whole "
                                           "curve."),
        CurveNetGenerator::numberAttribute(kCurveNetAreaParamStart, page, 0., -10., 10.,
                                           "Where the area starts, in Units; the curve is 0 before it, plus the constants."),
        CurveNetGenerator::numberAttribute(kCurveNetAreaParamEnd, page, 0., -10., 10.,
                                           "Where the area stops, in Units; the curve holds its value after it."),
        CurveNetOperator::unitsAttribute(page),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 1, 1);
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

std::size_t
clampedIndex(double index,
             std::size_t sampleCount)
{
    const double last = (double)(sampleCount - 1);
    const double rounded = std::round(index);

    if (!(rounded > 0.)) {
        return 0;
    }

    return (rounded >= last) ? sampleCount - 1 : (std::size_t)rounded;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetArea::BuildEffect(NodePtr node)
{
    return new CurveNetArea(node);
}

CurveNetArea::CurveNetArea(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetArea::~CurveNetArea()
{
}

void
CurveNetArea::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    const char* const wholeCook[] = {
        kCurveNetAreaParamOrder,
        kCurveNetAreaParamFirstConstant,
        kCurveNetAreaParamSecondConstant,
        kCurveNetAreaParamThirdConstant,
        kCurveNetAreaParamUnitValues,
        kCurveNetAreaParamStart,
        kCurveNetAreaParamEnd,
        kCurveNetOperatorParamUnits,
    };
    for (const char* attribute : wholeCook) {
        disableAnimation(attribute);
    }
}

CurveNetDemand
CurveNetArea::inputDemand(const CurveNetDemand& output,
                          int input,
                          const CurveNetDemandContext& context) const
{
    (void)input;
    if (output.isEmpty()) {
        return output;
    }
    double unitValuesIndex = 0., start = 0., unitsIndex = 0.;
    const std::pair<const char*, double*> wholeCook[] = {
        { kCurveNetAreaParamUnitValues, &unitValuesIndex },
        { kCurveNetAreaParamStart, &start },
        { kCurveNetOperatorParamUnits, &unitsIndex },
    };
    for (const std::pair<const char*, double*>& read : wholeCook) {
        if (!readValue(read.first, read.second, nullptr) || !std::isfinite(*read.second)) {
            return CurveNetOperator::fromIntervalStart(output, context);
        }
    }
    const bool relative = std::clamp((int)unitValuesIndex, 0, (int)CurveNetAreaUnitValues::RelativeToStartEnd) == (int)CurveNetAreaUnitValues::RelativeToStartEnd;
    const CurveNetUnits units = CurveNetOperator::unitsFromChoice(unitsIndex);
    // Every value sums the curve from Start on.
    CurveNetDemand ret = output;
    const double rates[] = { context.inputMinimumRate, context.inputMaximumRate };
    for (double rate : rates) {
        if (!(rate > 0.)) {
            continue;
        }
        const double from = (relative ? context.projectStartFrame : 0.) + CurveNetOperator::toFrames(start, units, rate, context.fps);
        ret = ret.united(CurveNetDemand::frames(from, from).widened(context.fps / rate, 0.));
    }

    return ret;
}

bool
CurveNetArea::cook(const CurveNetCookContext& context,
                   CurveNetSampleSet* out,
                   std::string* error)
{
    std::string scope;
    if (!readText(kCurveNetOperatorParamScope, &scope, error)) {
        return false;
    }
    double orderIndex = 0., unitValuesIndex = 0., unitsIndex = 0., start = 0., end = 0.;
    double constants[3] = { 0., 0., 0. };
    const std::pair<const char*, double*> wholeCook[] = {
        { kCurveNetAreaParamOrder, &orderIndex },
        { kCurveNetAreaParamFirstConstant, &constants[0] },
        { kCurveNetAreaParamSecondConstant, &constants[1] },
        { kCurveNetAreaParamThirdConstant, &constants[2] },
        { kCurveNetAreaParamUnitValues, &unitValuesIndex },
        { kCurveNetAreaParamStart, &start },
        { kCurveNetAreaParamEnd, &end },
        { kCurveNetOperatorParamUnits, &unitsIndex },
    };
    for (const std::pair<const char*, double*>& read : wholeCook) {
        if (!readValue(read.first, read.second, error)) {
            return false;
        }
    }
    if (!std::isfinite(start) || !std::isfinite(end) || !std::isfinite(constants[0]) || !std::isfinite(constants[1]) || !std::isfinite(constants[2])) {
        *error = "Start, End and the constants must be numbers";

        return false;
    }
    const int passes = 1 + std::clamp((int)orderIndex, 0, (int)CurveNetAreaOrder::Third);
    const bool relative = std::clamp((int)unitValuesIndex, 0, (int)CurveNetAreaUnitValues::RelativeToStartEnd) == (int)CurveNetAreaUnitValues::RelativeToStartEnd;
    const CurveNetUnits units = CurveNetOperator::unitsFromChoice(unitsIndex);

    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* outCurve, std::string* curveError) {
        std::vector<double>& y = outCurve->samples;
        const std::size_t n = y.size();
        if (n == 0) {
            return true;
        }
        std::size_t first = 0, last = 0;
        if (relative && in.isUnbounded()) {
            const CurveNetCookSettings& settings = context.settings();
            first = clampedIndex(in.indexAtFrame(CurveNetOperator::intervalStart(in, settings)) + CurveNetOperator::toSamples(start, units, in), n);
            last = clampedIndex(in.indexAtFrame(CurveNetOperator::intervalEnd(in, settings)) + CurveNetOperator::toSamples(end, units, in), n);
        } else if (relative) {
            first = clampedIndex(CurveNetOperator::toSamples(start, units, in), n);
            last = clampedIndex((double)(n - 1) + CurveNetOperator::toSamples(end, units, in), n);
        } else {
            first = clampedIndex(in.indexAtFrame(CurveNetOperator::toFrames(start, units, in)), n);
            last = clampedIndex(in.indexAtFrame(CurveNetOperator::toFrames(end, units, in)), n);
        }
        const bool empty = last < first;
        const double h = CurveNetOperator::unitsPerSample(units, in);

        std::vector<double> x;
        for (int pass = 0; pass < passes; ++pass) {
            x.swap(y);
            y.assign(n, 0.);
            if (!empty) {
                for (std::size_t i = first + 1; i <= last; ++i) {
                    if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                        return false;
                    }
                    y[i] = y[i - 1] + (x[i - 1] + x[i]) * 0.5 * h;
                }
                std::fill(y.begin() + last + 1, y.end(), y[last]);
            }
            for (std::size_t i = 0; i < n; ++i) {
                y[i] += constants[pass];
            }
            if (context.isCancelled()) {
                return false;
            }
        }
        for (const double value : y) {
            if (!std::isfinite(value)) {
                *curveError = "The area of the curve " + in.name() + " is too large for a number";

                return false;
            }
        }

        return true;
    };

    return CurveNetOperator::cookScopedCurves(context, context.input(0), scope, fn, out, error);
}

void
registerCurveNetAreaPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(areaLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
