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

#include "CurveNetDelete.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kDeletePage = "Controls";

NetworkNodeLayout
deleteLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_DELETE;
    layout.label = "Delete";
    layout.description = "Removes curves, or keeps only them: curves are selected by name or number, by where their "
                         "values lie, and by whether they are constant.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetDelete.png";
    layout.category = "Combine";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kDeletePage };
    layout.searchAliases = { "remove", "drop", "extract", "select", "filter curves", "keep" };
    layout.buildEffect = &CurveNetDelete::BuildEffect;

    const std::string page = kDeletePage;
    layout.attributes = {
        CurveNetGenerator::choiceAttribute(kCurveNetDeleteParamDelete, page, { "scopedCurves", "nonScopedCurves" },
                                           (int)CurveNetDeleteMode::ScopedCurves,
                                           "Scoped Curves removes the selected curves and keeps the others; Non Scoped "
                                           "Curves keeps the selected curves and removes the others."),
        CurveNetGenerator::choiceAttribute(kCurveNetDeleteParamSelectCurves, page, { "byNames", "byNumbers" },
                                           (int)CurveNetDeleteSelect::ByNames,
                                           "Whether curves are selected by their names, with Curve Names, or by their "
                                           "numbers in input order, with Curve Numbers."),
        CurveNetGenerator::curveNameAttribute(kCurveNetDeleteParamCurveNames, page, "",
                                              "The names of the curves to select, separated by spaces, where * matches "
                                              "any run of characters and ? any one character. Empty selects none."),
        CurveNetGenerator::curveNameAttribute(kCurveNetDeleteParamCurveNumbers, page, "",
                                              "The numbers of the curves to select, counting from 0 in input order: "
                                              "numbers and ranges separated by spaces or commas, such as 0 2-4 or 1-9:2 "
                                              "(every second number). Empty selects none."),
        CurveNetGenerator::choiceAttribute(kCurveNetDeleteParamCurveValue, page,
                                           { "off", "completelyWithinRange", "partiallyWithinRange", "completelyOutsideRange" },
                                           (int)CurveNetDeleteValue::Off,
                                           "Narrows the selection to the curves whose samples all lie within Value Range, "
                                           "of which at least one sample does, or of which none does. Off does not look "
                                           "at the values."),
        CurveNetOperator::tupleAttribute(kCurveNetDeleteParamValueRange, page, { 0., 1. }, { "min", "max" }, -1., 1.,
                                         "The lowest and highest value of the range Curve Value tests samples against, "
                                         "both included."),
        CurveNetOperator::switchAttribute(kCurveNetDeleteParamSelectConstant, page, false,
                                          "Narrows the selection to the curves whose samples all hold the same value."),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 1, 1);
    layout.attributes.back().hint = "The curves to select from.";
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

bool
parseNumber(const std::string& text,
            std::size_t* value)
{
    if (text.empty() || !std::all_of(text.begin(), text.end(), [](char c) { return std::isdigit((unsigned char)c); })) {
        return false;
    }
    errno = 0;
    const unsigned long long parsed = std::strtoull(text.c_str(), nullptr, 10);
    if ((errno == ERANGE) || (parsed > (unsigned long long)SIZE_MAX)) {
        return false;
    }
    *value = (std::size_t)parsed;

    return true;
}

// Whether samples lie against [low, high] as test asks; false when cancelled, leaving *selected.
bool
valueSelects(const CurveNetCookContext& context,
             const std::vector<double>& samples,
             CurveNetDeleteValue test,
             double low,
             double high,
             bool* selected)
{
    bool anyInside = false, allInside = true;

    for (std::size_t i = 0; i < samples.size(); ++i) {
        if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
            return false;
        }
        const bool inside = (samples[i] >= low) && (samples[i] <= high);
        anyInside = anyInside || inside;
        allInside = allInside && inside;
    }
    switch (test) {
    case CurveNetDeleteValue::Off:
        *selected = true;
        break;
    case CurveNetDeleteValue::CompletelyWithinRange:
        *selected = allInside;
        break;
    case CurveNetDeleteValue::PartiallyWithinRange:
        *selected = anyInside;
        break;
    case CurveNetDeleteValue::CompletelyOutsideRange:
        *selected = !anyInside;
        break;
    }

    return true;
}

bool
isConstant(const CurveNetCookContext& context,
           const std::vector<double>& samples,
           bool* constant)
{
    *constant = true;
    for (std::size_t i = 1; i < samples.size(); ++i) {
        if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
            return false;
        }
        if (samples[i] != samples[0]) {
            *constant = false;
            break;
        }
    }

    return true;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

bool
CurveNetDelete::NumberRange::contains(std::size_t number) const
{
    const std::size_t low = std::min(first, last);
    const std::size_t high = std::max(first, last);
    if ((number < low) || (number > high)) {
        return false;
    }
    const std::size_t distance = (first <= last) ? number - first : first - number;

    return distance % step == 0;
}

EffectInstance*
CurveNetDelete::BuildEffect(NodePtr node)
{
    return new CurveNetDelete(node);
}

CurveNetDelete::CurveNetDelete(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetDelete::~CurveNetDelete()
{
}

void
CurveNetDelete::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    const char* const wholeCook[] = {
        kCurveNetDeleteParamDelete,
        kCurveNetDeleteParamSelectCurves,
        kCurveNetDeleteParamCurveNames,
        kCurveNetDeleteParamCurveNumbers,
        kCurveNetDeleteParamCurveValue,
        kCurveNetDeleteParamValueRange,
        kCurveNetDeleteParamSelectConstant,
    };
    for (const char* attribute : wholeCook) {
        disableAnimation(attribute);
    }
    refreshDeleteEnabled();
}

void
CurveNetDelete::onKnobsLoaded()
{
    CurveNetNode::onKnobsLoaded();
    refreshDeleteEnabled();
}

bool
CurveNetDelete::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec view,
                            double time,
                            bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if ((k == getAttributeKnob(kCurveNetDeleteParamSelectCurves).get()) || (k == getAttributeKnob(kCurveNetDeleteParamCurveValue).get())) {
        refreshDeleteEnabled();

        return true;
    }

    return handled;
}

void
CurveNetDelete::refreshDeleteEnabled()
{
    double value = 0.;

    if (readValue(kCurveNetDeleteParamSelectCurves, &value, nullptr)) {
        const bool byNumbers = (int)value == (int)CurveNetDeleteSelect::ByNumbers;
        setAttributeEnabled(kCurveNetDeleteParamCurveNames, !byNumbers);
        setAttributeEnabled(kCurveNetDeleteParamCurveNumbers, byNumbers);
    }
    if (readValue(kCurveNetDeleteParamCurveValue, &value, nullptr)) {
        setAttributeEnabled(kCurveNetDeleteParamValueRange, (int)value != (int)CurveNetDeleteValue::Off);
    }
}

bool
CurveNetDelete::parseNumbers(const std::string& text,
                             std::vector<NumberRange>* numbers,
                             std::string* error)
{
    std::vector<NumberRange> ret;
    std::string spaced = text;
    std::replace(spaced.begin(), spaced.end(), ',', ' ');
    std::size_t at = 0;

    while (at < spaced.size()) {
        if (std::isspace((unsigned char)spaced[at])) {
            ++at;
            continue;
        }
        std::size_t end = at;
        while ((end < spaced.size()) && !std::isspace((unsigned char)spaced[end])) {
            ++end;
        }
        const std::string token = spaced.substr(at, end - at);
        at = end;

        NumberRange range;
        const std::size_t dash = token.find('-');
        const std::size_t colon = token.find(':');
        bool valid = true;
        if (dash == std::string::npos) {
            valid = (colon == std::string::npos) && parseNumber(token, &range.first);
            range.last = range.first;
        } else {
            const std::string lastText = token.substr(dash + 1, (colon == std::string::npos) ? std::string::npos : colon - dash - 1);
            valid = (colon == std::string::npos || colon > dash) && parseNumber(token.substr(0, dash), &range.first) && parseNumber(lastText, &range.last);
            if (valid && (colon != std::string::npos)) {
                valid = parseNumber(token.substr(colon + 1), &range.step) && (range.step > 0);
            }
        }
        if (!valid) {
            *error = "Curve Numbers holds \"" + token + "\", which is not a number, a range A-B or a range A-B:S with a step above 0";

            return false;
        }
        ret.push_back(range);
    }
    *numbers = std::move(ret);

    return true;
} // CurveNetDelete::parseNumbers

CurveNetDemand
CurveNetDelete::inputDemand(const CurveNetDemand& output,
                            int input,
                            const CurveNetDemandContext& context) const
{
    (void)input;

    return CurveNetOperator::withInterval(output, context);
}

bool
CurveNetDelete::cook(const CurveNetCookContext& context,
                     CurveNetSampleSet* out,
                     std::string* error)
{
    double deleteIndex = 0., selectIndex = 0., valueIndex = 0., low = 0., high = 0., constantValue = 0.;
    const std::pair<const char*, double*> wholeCook[] = {
        { kCurveNetDeleteParamDelete, &deleteIndex },
        { kCurveNetDeleteParamSelectCurves, &selectIndex },
        { kCurveNetDeleteParamCurveValue, &valueIndex },
        { kCurveNetDeleteParamSelectConstant, &constantValue },
    };
    for (const std::pair<const char*, double*>& read : wholeCook) {
        if (!readValue(read.first, read.second, error)) {
            return false;
        }
    }
    if (!readValue(kCurveNetDeleteParamValueRange, &low, error, 0) || !readValue(kCurveNetDeleteParamValueRange, &high, error, 1)) {
        return false;
    }
    std::string namesText, numbersText;
    if (!readText(kCurveNetDeleteParamCurveNames, &namesText, error) || !readText(kCurveNetDeleteParamCurveNumbers, &numbersText, error)) {
        return false;
    }
    const bool keepSelected = std::clamp((int)deleteIndex, 0, (int)CurveNetDeleteMode::NonScopedCurves) == (int)CurveNetDeleteMode::NonScopedCurves;
    const bool byNumbers = std::clamp((int)selectIndex, 0, (int)CurveNetDeleteSelect::ByNumbers) == (int)CurveNetDeleteSelect::ByNumbers;
    const CurveNetDeleteValue valueTest = (CurveNetDeleteValue)std::clamp((int)valueIndex, 0, (int)CurveNetDeleteValue::CompletelyOutsideRange);
    const bool selectConstant = constantValue != 0.;

    const CurveNetSampleSetConstPtr input = context.input(0);
    if (!input) {
        return !context.isCancelled();
    }
    std::vector<NumberRange> numbers;
    std::set<std::string> named;
    if (byNumbers) {
        if (!parseNumbers(numbersText, &numbers, error)) {
            return false;
        }
    } else {
        std::vector<std::string> names;
        for (std::size_t c = 0; c < input->curveCount(); ++c) {
            names.push_back(input->curve(c).name());
        }
        const std::vector<std::string> matched = matchCurveNames(namesText, names);
        named.insert(matched.begin(), matched.end());
    }

    for (std::size_t c = 0; c < input->curveCount(); ++c) {
        const CurveNetSampleSet::SampledCurve& curve = input->curve(c);
        bool selected = false;
        if (byNumbers) {
            selected = std::any_of(numbers.begin(), numbers.end(), [c](const NumberRange& range) { return range.contains(c); });
        } else {
            selected = named.count(curve.name()) > 0;
        }
        // An unbounded curve is tested over its interval, the project range, so that the frames
        // asked do not change which curves are deleted.
        CurveNetDescription interval;
        const std::vector<double>* tested = &curve.samples();
        if (selected && curve.isUnbounded() && ((valueTest != CurveNetDeleteValue::Off) || selectConstant)) {
            const CurveNetCookSettings& settings = context.settings();
            if (!CurveNetOperator::window(context, curve, CurveNetOperator::intervalStart(curve, settings), CurveNetOperator::intervalEnd(curve, settings), &interval, error)) {
                return false;
            }
            tested = &interval.samples;
        }
        if (selected && (valueTest != CurveNetDeleteValue::Off)) {
            if (!valueSelects(context, *tested, valueTest, low, high, &selected)) {
                return false;
            }
        }
        if (selected && selectConstant) {
            if (!isConstant(context, *tested, &selected)) {
                return false;
            }
        }
        if (selected != keepSelected) {
            continue;
        }
        CurveNetDescription description;
        if (!CurveNetOperator::describe(context, curve, &description)) {
            return false;
        }
        CurveNetOperator::applyCurvePage(context.settings(), &description);
        if (!out->addCurve(std::move(description), error)) {
            return false;
        }
    }

    return !context.isCancelled();
} // CurveNetDelete::cook

void
registerCurveNetDeletePlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(deleteLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
