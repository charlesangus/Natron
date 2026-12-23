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

#include "CurveNetShift.h"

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
#include "Engine/Nodes/Network/NetworkPorts.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kShiftPage = "Controls";

NetworkNodeLayout
shiftLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_SHIFT;
    layout.label = "Shift";
    layout.description = "Moves curves in time, keeping their samples: their first or last sample is placed at a new "
                         "time, or moved by an offset.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetShift.png";
    layout.category = "Timing";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kShiftPage };
    layout.searchAliases = { "offset", "delay", "move", "slip", "time offset", "align" };
    layout.buildEffect = &CurveNetShift::BuildEffect;

    const std::string page = kShiftPage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetGenerator::choiceAttribute(kCurveNetShiftParamReference, page, { "startPosition", "endPosition" },
                                           (int)CurveNetShiftReference::StartPosition,
                                           "Which end of each curve is placed: its first sample, at Start, or its last "
                                           "sample, at End."),
        CurveNetGenerator::choiceAttribute(kCurveNetShiftParamUnitValues, page, { "absolute", "relativeToStartEnd" },
                                           (int)CurveNetUnitValues::RelativeToStartEnd,
                                           "How Start and End are measured: as times from frame 0, or Start from each "
                                           "curve's first sample and End from its last, so that 0 leaves the curves where "
                                           "they are. With curves in the in1 input, relative times are measured from their "
                                           "interval instead."),
        CurveNetGenerator::numberAttribute(kCurveNetShiftParamStart, page, 0., -10., 10.,
                                           "Where the first sample goes, in Units, when Reference is Start Position."),
        CurveNetGenerator::numberAttribute(kCurveNetShiftParamEnd, page, 0., -10., 10.,
                                           "Where the last sample goes, in Units, when Reference is End Position."),
        CurveNetGenerator::numberAttribute(kCurveNetShiftParamScrollOffset, page, 0., -10., 10.,
                                           "A further move of the curves, in Units, added after Start or End has placed "
                                           "them."),
        CurveNetOperator::unitsAttribute(page),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 2, 1);
    layout.attributes.back().hint = "Optional curves whose interval Start and End are measured from when Unit Values is "
                                    "Relative To Start End: Start from their earliest first sample and End from their "
                                    "latest last sample.";
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetShift::BuildEffect(NodePtr node)
{
    return new CurveNetShift(node);
}

CurveNetShift::CurveNetShift(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetShift::~CurveNetShift()
{
}

void
CurveNetShift::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    const char* const wholeCook[] = {
        kCurveNetShiftParamReference,
        kCurveNetShiftParamUnitValues,
        kCurveNetShiftParamStart,
        kCurveNetShiftParamEnd,
        kCurveNetShiftParamScrollOffset,
        kCurveNetOperatorParamUnits,
    };
    for (const char* attribute : wholeCook) {
        disableAnimation(attribute);
    }
    refreshShiftEnabled();
}

void
CurveNetShift::onKnobsLoaded()
{
    CurveNetNode::onKnobsLoaded();
    refreshShiftEnabled();
}

bool
CurveNetShift::knobChanged(KnobI* k,
                           ValueChangedReasonEnum reason,
                           ViewSpec view,
                           double time,
                           bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if (k == getAttributeKnob(kCurveNetShiftParamReference).get()) {
        refreshShiftEnabled();

        return true;
    }

    return handled;
}

void
CurveNetShift::refreshShiftEnabled()
{
    double value = 0.;

    if (readValue(kCurveNetShiftParamReference, &value, nullptr)) {
        const bool end = (int)value == (int)CurveNetShiftReference::EndPosition;
        setAttributeEnabled(kCurveNetShiftParamStart, !end);
        setAttributeEnabled(kCurveNetShiftParamEnd, end);
    }
}

struct CurveNetShift::Placement {
    bool byEnd = false;
    bool relative = false;
    CurveNetUnits units = CurveNetUnits::Seconds;
    double start = 0.;
    double end = 0.;
    double scroll = 0.;
};

bool
CurveNetShift::readPlacement(Placement* placement,
                             std::string* error) const
{
    double referenceIndex = 0., unitValuesIndex = 0., unitsIndex = 0.;
    const std::pair<const char*, double*> wholeCook[] = {
        { kCurveNetShiftParamReference, &referenceIndex },
        { kCurveNetShiftParamUnitValues, &unitValuesIndex },
        { kCurveNetShiftParamStart, &placement->start },
        { kCurveNetShiftParamEnd, &placement->end },
        { kCurveNetShiftParamScrollOffset, &placement->scroll },
        { kCurveNetOperatorParamUnits, &unitsIndex },
    };
    for (const std::pair<const char*, double*>& read : wholeCook) {
        if (!readValue(read.first, read.second, error)) {
            return false;
        }
    }
    if (!std::isfinite(placement->start) || !std::isfinite(placement->end) || !std::isfinite(placement->scroll)) {
        if (error) {
            *error = "Start, End and Scroll Offset must be numbers";
        }

        return false;
    }
    placement->byEnd = std::clamp((int)referenceIndex, 0, (int)CurveNetShiftReference::EndPosition) == (int)CurveNetShiftReference::EndPosition;
    placement->relative = CurveNetOperator::unitValuesFromChoice(unitValuesIndex) == CurveNetUnitValues::RelativeToStartEnd;
    placement->units = CurveNetOperator::unitsFromChoice(unitsIndex);

    return true;
}

CurveNetDemand
CurveNetShift::inputDemand(const CurveNetDemand& output,
                           int input,
                           const CurveNetDemandContext& context) const
{
    const CurveNetDemand projectRange = context.projectRange();
    const std::vector<std::string> ports = getPorts();
    const int port = CurveNetOperator::portOfInput(ports, input);
    if (port != 0) {
        return projectRange;
    }
    Placement placement;
    if (!readPlacement(&placement, nullptr)) {
        return output;
    }
    const int referencePort = (int)(std::find(ports.begin(), ports.end(), CurveNetOperator::inputName(1)) - ports.begin());
    const NodePtr node = getNode();
    if (placement.relative && node && (referencePort < (int)ports.size()) && networkInputOf(*node, referencePort)) {
        return projectRange;
    }

    // A time in Samples is a span of frames that depends on the rate of each curve.
    CurveNetDemand ret;
    const double rates[] = { context.inputMinimumRate, context.inputMaximumRate };
    for (double rate : rates) {
        if (!(rate > 0.)) {
            continue;
        }
        const double by = CurveNetOperator::toFrames(placement.byEnd ? placement.end : placement.start, placement.units, rate, context.fps);
        double offset = by + CurveNetOperator::toFrames(placement.scroll, placement.units, rate, context.fps);
        if (!placement.relative) {
            double anchor = context.projectStartFrame;
            if (placement.byEnd) {
                const double length = std::max(0., context.projectEndFrame - context.projectStartFrame);
                anchor += (rate == context.fps) ? std::ceil(length - 1e-9) : std::ceil(length * rate / context.fps - 1e-9) * context.fps / rate;
            }
            offset -= anchor;
        }
        ret = ret.united(output.shifted(-offset));
    }
    // A move by part of a sample reads between samples, cubically two on either side.
    const double margin = context.framesOfSamples(2.);

    return ret.isEmpty() ? output : ret.widened(margin, margin);
}

bool
CurveNetShift::cook(const CurveNetCookContext& context,
                    CurveNetSampleSet* out,
                    std::string* error)
{
    std::string scope;
    if (!readText(kCurveNetOperatorParamScope, &scope, error)) {
        return false;
    }
    Placement placement;
    if (!readPlacement(&placement, error)) {
        return false;
    }
    const bool byEnd = placement.byEnd;
    const bool relative = placement.relative;
    const CurveNetUnits units = placement.units;
    const CurveNetCookSettings& settings = context.settings();

    const std::vector<CurveNetSampleSetConstPtr> inputs = CurveNetOperator::inputsByPort(context, getPorts(), 2);
    bool hasReference = false;
    double referenceStart = 0., referenceEnd = 0.;
    if (const CurveNetSampleSetConstPtr reference = inputs[1]) {
        for (std::size_t c = 0; c < reference->curveCount(); ++c) {
            const CurveNetSampleSet::SampledCurve& curve = reference->curve(c);
            const double curveStart = CurveNetOperator::intervalStart(curve, settings);
            const double curveEnd = CurveNetOperator::intervalEnd(curve, settings);
            referenceStart = hasReference ? std::min(referenceStart, curveStart) : curveStart;
            referenceEnd = hasReference ? std::max(referenceEnd, curveEnd) : curveEnd;
            hasReference = true;
        }
    }
    CurveNetSampleSetConstPtr source = inputs[0];
    if (relative && hasReference && !CurveNetOperator::boundedInput(context, inputs[0], &source, error)) {
        return false;
    }

    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* outCurve, std::string* curveError) {
        const double inStart = CurveNetOperator::intervalStart(in, settings);
        const double inEnd = CurveNetOperator::intervalEnd(in, settings);
        double newStart = 0.;
        if (byEnd) {
            const double from = hasReference ? referenceEnd : inEnd;
            const double newEnd = (relative ? from : 0.) + CurveNetOperator::toFrames(placement.end, units, in);
            newStart = newEnd - (inEnd - inStart);
        } else {
            const double from = hasReference ? referenceStart : inStart;
            newStart = (relative ? from : 0.) + CurveNetOperator::toFrames(placement.start, units, in);
        }
        newStart += CurveNetOperator::toFrames(placement.scroll, units, in);
        // An unbounded curve moves by as much as its interval does.
        newStart += in.startFrame() - inStart;
        if (!std::isfinite(newStart)) {
            *curveError = "The new start of the curve " + in.name() + " is too large for a number";

            return false;
        }
        outCurve->startFrame = newStart;

        return !context.isCancelled();
    };

    return CurveNetOperator::cookScopedCurves(context, source, scope, fn, out, error);
}

void
registerCurveNetShiftPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(shiftLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
