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

#include "CurveNetSwitch.h"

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

const char* const kSwitchPage = "Controls";

NetworkNodeLayout
switchLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_SWITCH;
    layout.label = "Switch";
    layout.description = "Passes one of its inputs through unchanged, picked by Index or by the value of the first "
                         "input's first curve.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetSwitch.png";
    layout.category = "Combine";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kSwitchPage };
    layout.searchAliases = { "switch", "select input", "choose", "pick" };
    layout.buildEffect = &CurveNetSwitch::BuildEffect;

    const std::string page = kSwitchPage;
    NetworkAttribute index = CurveNetGenerator::numberAttribute(kCurveNetSwitchParamIndex, page, 0., 0., kCurveNetSwitchInputCount - 1,
                                                                "Which input passes through: 0 for in, k for in<k>. With "
                                                                "First Input Is Index on it is not used. Clamped to 0 and "
                                                                "to the last connected input.");
    index.knob = NetworkKnobKind::Int;
    layout.attributes = {
        CurveNetOperator::switchAttribute(kCurveNetSwitchParamFirstInputIsIndex, page, false,
                                          "Takes the index from the in input instead of Index: the value of its first "
                                          "curve at frame 1, rounded down, where 0 picks in1 and k picks in<k+1>."),
        index,
    };
    CurveNetOperator::addInputAttributes(&layout, page, kCurveNetSwitchInputCount, 2);
    layout.attributes[2].hint = "The curves passed through at index 0, or the index curve when First Input Is Index "
                                "is on.";
    for (std::size_t a = 3; a < layout.attributes.size(); ++a) {
        layout.attributes[a].hint = "Curves to pass through at a later index.";
    }
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetSwitch::BuildEffect(NodePtr node)
{
    return new CurveNetSwitch(node);
}

CurveNetSwitch::CurveNetSwitch(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetSwitch::~CurveNetSwitch()
{
}

void
CurveNetSwitch::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetSwitchParamFirstInputIsIndex);
    refreshSwitchEnabled();
}

void
CurveNetSwitch::onKnobsLoaded()
{
    CurveNetNode::onKnobsLoaded();
    refreshSwitchEnabled();
}

bool
CurveNetSwitch::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec view,
                            double time,
                            bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if (k == getAttributeKnob(kCurveNetSwitchParamFirstInputIsIndex).get()) {
        refreshSwitchEnabled();

        return true;
    }

    return handled;
}

void
CurveNetSwitch::refreshSwitchEnabled()
{
    double value = 0.;

    if (readValue(kCurveNetSwitchParamFirstInputIsIndex, &value, nullptr)) {
        setAttributeEnabled(kCurveNetSwitchParamIndex, value == 0.);
    }
}

CurveNetDemand
CurveNetSwitch::inputDemand(const CurveNetDemand& output,
                            int input,
                            const CurveNetDemandContext& context) const
{
    double firstIsIndex = 0.;
    if ((CurveNetOperator::portOfInput(getPorts(), input) == 0) && readValue(kCurveNetSwitchParamFirstInputIsIndex, &firstIsIndex, nullptr) && (firstIsIndex != 0.)) {
        // The index is the first curve's value at frame 1.
        (void)context;

        return CurveNetDemand::frames(1., 1.);
    }

    return output;
}

bool
CurveNetSwitch::cook(const CurveNetCookContext& context,
                     CurveNetSampleSet* out,
                     std::string* error)
{
    double firstIsIndex = 0., indexValue = 0.;
    if (!readValue(kCurveNetSwitchParamFirstInputIsIndex, &firstIsIndex, error) || !readValue(kCurveNetSwitchParamIndex, &indexValue, error)) {
        return false;
    }
    const std::vector<CurveNetSampleSetConstPtr> inputs = CurveNetOperator::inputsByPort(context, getPorts(), kCurveNetSwitchInputCount);
    const int first = (firstIsIndex != 0.) ? 1 : 0;

    if (first == 1) {
        const CurveNetSampleSetConstPtr& indexSet = inputs[0];
        if (!indexSet || (indexSet->curveCount() == 0)) {
            context.addWarning("The in input has no curve to take the index from; index 0 is used");
            indexValue = 0.;
        } else {
            indexValue = indexSet->curve(0).sample(1.);
        }
    }
    int last = -1;
    for (int k = first; k < kCurveNetSwitchInputCount; ++k) {
        if (inputs[k]) {
            last = k - first;
        }
    }
    if (last < 0) {
        return !context.isCancelled();
    }

    const double floored = std::floor(indexValue);
    int index = 0;
    if (std::isnan(floored) || (floored < 0.)) {
        context.addWarning("Index " + std::to_string(indexValue) + " is below 0; index 0 is used");
    } else if (floored > (double)last) {
        index = last;
        context.addWarning("Index " + std::to_string(indexValue) + " is past the last connected input; index " + std::to_string(last) + " is used");
    } else {
        index = (int)floored;
    }

    const CurveNetSampleSetConstPtr& picked = inputs[index + first];
    if (!picked) {
        return !context.isCancelled();
    }
    for (std::size_t c = 0; c < picked->curveCount(); ++c) {
        CurveNetDescription description;
        if (!CurveNetOperator::describe(context, picked->curve(c), &description)) {
            return false;
        }
        CurveNetOperator::applyCurvePage(context.settings(), &description);
        if (!out->addCurve(std::move(description), error)) {
            return false;
        }
    }

    return !context.isCancelled();
} // CurveNetSwitch::cook

void
registerCurveNetSwitchPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(switchLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
