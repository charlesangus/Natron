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

bool
CurveNetShift::cook(const CurveNetCookContext& context,
                    CurveNetSampleSet* out,
                    std::string* error)
{
    std::string scope;
    if (!readText(kCurveNetOperatorParamScope, &scope, error)) {
        return false;
    }
    double referenceIndex = 0., unitValuesIndex = 0., unitsIndex = 0., start = 0., end = 0., scroll = 0.;
    const std::pair<const char*, double*> wholeCook[] = {
        { kCurveNetShiftParamReference, &referenceIndex },
        { kCurveNetShiftParamUnitValues, &unitValuesIndex },
        { kCurveNetShiftParamStart, &start },
        { kCurveNetShiftParamEnd, &end },
        { kCurveNetShiftParamScrollOffset, &scroll },
        { kCurveNetOperatorParamUnits, &unitsIndex },
    };
    for (const std::pair<const char*, double*>& read : wholeCook) {
        if (!readValue(read.first, read.second, error)) {
            return false;
        }
    }
    if (!std::isfinite(start) || !std::isfinite(end) || !std::isfinite(scroll)) {
        *error = "Start, End and Scroll Offset must be numbers";

        return false;
    }
    const bool byEnd = std::clamp((int)referenceIndex, 0, (int)CurveNetShiftReference::EndPosition) == (int)CurveNetShiftReference::EndPosition;
    const bool relative = CurveNetOperator::unitValuesFromChoice(unitValuesIndex) == CurveNetUnitValues::RelativeToStartEnd;
    const CurveNetUnits units = CurveNetOperator::unitsFromChoice(unitsIndex);

    const std::vector<CurveNetSampleSetConstPtr> inputs = CurveNetOperator::inputsByPort(context, getPorts(), 2);
    bool hasReference = false;
    double referenceStart = 0., referenceEnd = 0.;
    if (const CurveNetSampleSetConstPtr reference = inputs[1]) {
        for (std::size_t c = 0; c < reference->curveCount(); ++c) {
            const CurveNetSampleSet::SampledCurve& curve = reference->curve(c);
            referenceStart = hasReference ? std::min(referenceStart, curve.startFrame()) : curve.startFrame();
            referenceEnd = hasReference ? std::max(referenceEnd, curve.endFrame()) : curve.endFrame();
            hasReference = true;
        }
    }

    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* outCurve, std::string* curveError) {
        const double length = in.endFrame() - in.startFrame();
        double newStart = 0.;
        if (byEnd) {
            const double from = hasReference ? referenceEnd : in.endFrame();
            const double newEnd = (relative ? from : 0.) + CurveNetOperator::toFrames(end, units, in);
            newStart = newEnd - length;
        } else {
            const double from = hasReference ? referenceStart : in.startFrame();
            newStart = (relative ? from : 0.) + CurveNetOperator::toFrames(start, units, in);
        }
        newStart += CurveNetOperator::toFrames(scroll, units, in);
        if (!std::isfinite(newStart)) {
            *curveError = "The new start of the curve " + in.name() + " is too large for a number";

            return false;
        }
        outCurve->startFrame = newStart;

        return !context.isCancelled();
    };

    return CurveNetOperator::cookScopedCurves(context, inputs[0], scope, fn, out, error);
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
