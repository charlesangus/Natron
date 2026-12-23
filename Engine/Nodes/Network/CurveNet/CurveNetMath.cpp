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

#include "CurveNetMath.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include "Engine/Nodes/Network/CurveNet/CurveNetAlign.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kMathPage = "Controls";

const std::vector<std::string>&
opChoices()
{
    static const std::vector<std::string> choices = { "off", "negate", "positive", "root", "square", "inverse" };

    return choices;
}

const std::vector<std::string>&
combineChoices()
{
    static const std::vector<std::string> choices = { "off", "add", "subtract", "multiply", "divide", "average", "minimum", "maximum", "length" };

    return choices;
}

NetworkNodeLayout
mathLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_MATH;
    layout.label = "Math";
    layout.description = "Combines curves within each input and across inputs, and offsets, scales and remaps their "
                         "values.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetMath.png";
    layout.category = "Combine";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kMathPage };
    layout.searchAliases = { "math", "add", "multiply", "subtract", "divide", "average", "combine", "scale", "offset", "remap", "fit" };
    layout.buildEffect = &CurveNetMath::BuildEffect;

    const std::string page = kMathPage;
    const std::string opHint = "Negate flips the sign, Positive takes the absolute value, Root the square root, Square "
                               "multiplies the value by itself and Inverse takes 1 over it. Off leaves it.";
    const std::string combineHint = "Add sums the values, Subtract takes the later ones from the first, Multiply "
                                    "multiplies them, Divide divides the first by the later ones in turn, Average "
                                    "averages them, Minimum and Maximum take the lowest and highest, and Length the "
                                    "square root of the sum of their squares.";
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetGenerator::choiceAttribute(kCurveNetMathParamPreOp, page, opChoices(), (int)CurveNetMathOp::Off,
                                           "An operation on every input value before anything else. " + opHint),
        CurveNetGenerator::choiceAttribute(kCurveNetMathParamCombineCurves, page, combineChoices(), (int)CurveNetMathCombine::Off,
                                           "Combines the curves in Scope of each input into one curve, named after the "
                                           "first. "
                                               + combineHint + " Off keeps them apart."),
        CurveNetGenerator::choiceAttribute(kCurveNetMathParamCombineInputs, page, combineChoices(), (int)CurveNetMathCombine::Off,
                                           "Combines the matching curves of the inputs into one curve, named after the in "
                                           "input's. "
                                               + combineHint + " Off uses the in input alone."),
        CurveNetGenerator::choiceAttribute(kCurveNetMathParamPostOp, page, opChoices(), (int)CurveNetMathOp::Off,
                                           "An operation on every value after Combine Inputs. " + opHint),
        CurveNetGenerator::choiceAttribute(kCurveNetMathParamMatchBy, page, { "curveName", "curveNumber" },
                                           (int)CurveNetMathMatchBy::CurveName,
                                           "How Combine Inputs pairs the curves of the inputs: by name, each curve of the in "
                                           "input with the curve of the same name in each other input, or by number in "
                                           "input order, where an input with fewer curves repeats them from its first."),
        CurveNetGenerator::choiceAttribute(kCurveNetMathParamMatchFailure, page, { "error", "warning", "ignore" },
                                           (int)CurveNetMathMatchFailure::Error,
                                           "What happens when an input has no curve to pair: Error stops the cook, Warning "
                                           "warns and combines the curves that were found, and Ignore combines them "
                                           "silently."),
        alignAttribute(page),
        CurveNetOperator::rateMatchAttribute(page),
        CurveNetGenerator::numberAttribute(kCurveNetMathParamPreAdd, page, 0., -10., 10.,
                                           "Added to every value before Multiply."),
        CurveNetGenerator::numberAttribute(kCurveNetMathParamMultiply, page, 1., -10., 10.,
                                           "Multiplies every value, after Pre Add and before Post Add."),
        CurveNetGenerator::numberAttribute(kCurveNetMathParamPostAdd, page, 0., -10., 10.,
                                           "Added to every value after Multiply."),
        CurveNetOperator::tupleAttribute(kCurveNetMathParamFromRange, page, { 0., 1. }, { "from", "to" }, -1., 1.,
                                         "The range of values mapped onto To Range: its first end goes to To Range's "
                                         "first end and its second to the second, and the values in between and beyond "
                                         "follow in proportion. The two ends must differ unless the two ranges are equal."),
        CurveNetOperator::tupleAttribute(kCurveNetMathParamToRange, page, { 0., 1. }, { "from", "to" }, -1., 1.,
                                         "The range From Range is mapped onto. Equal ranges leave the values as they are."),
    };
    const std::size_t firstInput = layout.attributes.size();
    CurveNetOperator::addInputAttributes(&layout, page, kCurveNetMathInputCount, 2);
    for (std::size_t a = firstInput; a < layout.attributes.size(); ++a) {
        layout.attributes[a].hint = (a == firstInput) ? "The curves to change, whose names the combined curves take." : "Curves combined with the in input's by Combine Inputs.";
    }
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

typedef const CurveNetSampleSet::SampledCurve* SampledCurvePtr;

// One output curve: a source curve passed through, or groups combined, one group per input.
struct MathPlan {
    std::string name;
    SampledCurvePtr passThrough = nullptr;
    std::vector<std::vector<SampledCurvePtr>> groups;
};

struct MathSettings {
    CurveNetMathOp preOp = CurveNetMathOp::Off;
    CurveNetMathOp postOp = CurveNetMathOp::Off;
    CurveNetMathCombine combineCurves = CurveNetMathCombine::Off;
    CurveNetMathCombine combineInputs = CurveNetMathCombine::Off;
    CurveNetMathMatchBy matchBy = CurveNetMathMatchBy::CurveName;
    CurveNetAlign align = CurveNetAlign::ExtendToMinMax;
    CurveNetRateMatch rateMatch = CurveNetRateMatch::FirstInput;
};

// The curves of input whose names scope matches, in input order.
std::vector<SampledCurvePtr>
scopedCurves(const CurveNetSampleSetConstPtr& input,
             const std::string& scope)
{
    std::vector<SampledCurvePtr> ret;
    if (!input) {
        return ret;
    }
    std::vector<std::string> names;
    for (std::size_t c = 0; c < input->curveCount(); ++c) {
        names.push_back(input->curve(c).name());
    }
    const std::vector<std::string> matched = matchCurveNames(scope, names);
    const std::set<std::string> inScope(matched.begin(), matched.end());
    for (std::size_t c = 0; c < input->curveCount(); ++c) {
        if (inScope.count(input->curve(c).name())) {
            ret.push_back(&input->curve(c));
        }
    }

    return ret;
}

// name, or name with the smallest number from 1 appended that is not in used; adds it to used.
std::string
uniqueName(const std::string& name,
           std::set<std::string>* used)
{
    std::string ret = name;
    for (unsigned long long n = 1; used->count(ret); ++n) {
        ret = name + std::to_string(n);
    }
    used->insert(ret);

    return ret;
}

/**
 * @brief The output curves of a cook in output order: the in input's curves, each passed through
 * or replaced by a combination, then combinations the in input has no curve for. Each input with no
 * curve to pair adds a message to failures.
 **/
std::vector<MathPlan>
planMath(const std::vector<CurveNetSampleSetConstPtr>& inputs,
         const std::string& scope,
         const MathSettings& settings,
         std::vector<std::string>* failures)
{
    std::vector<int> taking;
    for (int j = 0; j < (int)inputs.size(); ++j) {
        if (inputs[j] && ((j == 0) || (settings.combineInputs != CurveNetMathCombine::Off))) {
            taking.push_back(j);
        }
    }
    std::vector<std::vector<SampledCurvePtr>> scoped(inputs.size());
    for (int j : taking) {
        scoped[j] = scopedCurves(inputs[j], scope);
    }
    const CurveNetSampleSetConstPtr& first = inputs[0];
    const std::set<SampledCurvePtr> firstScoped(scoped[0].begin(), scoped[0].end());

    // Each scoped curve of the in input maps to the computed plan that takes its place, or to none.
    std::vector<MathPlan> computed;
    std::map<SampledCurvePtr, int> placeOf;

    if (settings.combineCurves != CurveNetMathCombine::Off) {
        MathPlan plan;
        for (int j : taking) {
            if (scoped[j].empty()) {
                failures->push_back("The " + CurveNetOperator::inputName(j) + " input has no curve in Scope");
            } else {
                plan.groups.push_back(scoped[j]);
            }
        }
        if (!plan.groups.empty()) {
            plan.name = plan.groups[0][0]->name();
            if (!scoped[0].empty()) {
                placeOf[scoped[0][0]] = 0;
            }
            computed.push_back(plan);
        }
    } else if ((settings.combineInputs == CurveNetMathCombine::Off) || (settings.matchBy == CurveNetMathMatchBy::CurveName)) {
        for (SampledCurvePtr curve : scoped[0]) {
            MathPlan plan;
            plan.name = curve->name();
            plan.groups.push_back({ curve });
            for (int j : taking) {
                if (j == 0) {
                    continue;
                }
                SampledCurvePtr match = nullptr;
                for (SampledCurvePtr candidate : scoped[j]) {
                    if (candidate->name() == curve->name()) {
                        match = candidate;
                        break;
                    }
                }
                if (match) {
                    plan.groups.push_back({ match });
                } else {
                    failures->push_back("The " + CurveNetOperator::inputName(j) + " input has no curve " + curve->name());
                }
            }
            placeOf[curve] = (int)computed.size();
            computed.push_back(plan);
        }
    } else {
        std::size_t count = 0;
        for (int j : taking) {
            count = std::max(count, scoped[j].size());
        }
        for (int j : taking) {
            if (scoped[j].size() < count) {
                failures->push_back("The " + CurveNetOperator::inputName(j) + " input has " + std::to_string(scoped[j].size()) + " curves in Scope and is paired with " + std::to_string(count));
            }
        }
        for (std::size_t k = 0; k < count; ++k) {
            MathPlan plan;
            for (int j : taking) {
                if (!scoped[j].empty()) {
                    plan.groups.push_back({ scoped[j][k % scoped[j].size()] });
                }
            }
            for (int j : taking) {
                if (k < scoped[j].size()) {
                    plan.name = scoped[j][k]->name();
                    break;
                }
            }
            if (k < scoped[0].size()) {
                placeOf[scoped[0][k]] = (int)k;
            }
            computed.push_back(plan);
        }
    }

    std::vector<MathPlan> ret;
    std::vector<bool> placed(computed.size(), false);
    std::set<std::string> used;
    for (std::size_t c = 0; first && c < first->curveCount(); ++c) {
        SampledCurvePtr curve = &first->curve(c);
        if (!firstScoped.count(curve)) {
            used.insert(curve->name());
        }
    }
    for (std::size_t c = 0; first && c < first->curveCount(); ++c) {
        SampledCurvePtr curve = &first->curve(c);
        if (!firstScoped.count(curve)) {
            MathPlan plan;
            plan.name = curve->name();
            plan.passThrough = curve;
            ret.push_back(plan);
            continue;
        }
        const std::map<SampledCurvePtr, int>::const_iterator place = placeOf.find(curve);
        if (place != placeOf.end()) {
            MathPlan plan = computed[place->second];
            plan.name = uniqueName(plan.name, &used);
            placed[place->second] = true;
            ret.push_back(plan);
        }
    }
    for (std::size_t p = 0; p < computed.size(); ++p) {
        if (!placed[p]) {
            MathPlan plan = computed[p];
            plan.name = uniqueName(plan.name, &used);
            ret.push_back(plan);
        }
    }

    return ret;
} // planMath

// A knob dimension's values over the samples of the aligned frame.
struct SampledParam {
    KnobIPtr knob;
    int dimension = 0;
    CurveNetKnobValues values;
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetMath::BuildEffect(NodePtr node)
{
    return new CurveNetMath(node);
}

CurveNetMath::CurveNetMath(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetMath::~CurveNetMath()
{
}

void
CurveNetMath::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    const char* const wholeCook[] = {
        kCurveNetOperatorParamScope,
        kCurveNetMathParamPreOp,
        kCurveNetMathParamCombineCurves,
        kCurveNetMathParamCombineInputs,
        kCurveNetMathParamPostOp,
        kCurveNetMathParamMatchBy,
        kCurveNetMathParamMatchFailure,
        kCurveNetAlignParamAlign,
        kCurveNetOperatorParamRateMatch,
    };
    for (const char* attribute : wholeCook) {
        disableAnimation(attribute);
    }
    refreshMathEnabled();
}

void
CurveNetMath::onKnobsLoaded()
{
    CurveNetNode::onKnobsLoaded();
    refreshMathEnabled();
}

bool
CurveNetMath::knobChanged(KnobI* k,
                          ValueChangedReasonEnum reason,
                          ViewSpec view,
                          double time,
                          bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if ((k == getAttributeKnob(kCurveNetMathParamCombineCurves).get()) || (k == getAttributeKnob(kCurveNetMathParamCombineInputs).get())) {
        refreshMathEnabled();

        return true;
    }

    return handled;
}

void
CurveNetMath::refreshMathEnabled()
{
    double combineCurves = 0., combineInputs = 0.;

    if (readValue(kCurveNetMathParamCombineCurves, &combineCurves, nullptr) && readValue(kCurveNetMathParamCombineInputs, &combineInputs, nullptr)) {
        const bool inputsCombine = (int)combineInputs != (int)CurveNetMathCombine::Off;
        setAttributeEnabled(kCurveNetMathParamMatchBy, inputsCombine && ((int)combineCurves == (int)CurveNetMathCombine::Off));
        setAttributeEnabled(kCurveNetMathParamMatchFailure, inputsCombine);
    }
}

double
CurveNetMath::applyOp(CurveNetMathOp op,
                      double value)
{
    switch (op) {
    case CurveNetMathOp::Off:
        break;
    case CurveNetMathOp::Negate:
        return -value;
    case CurveNetMathOp::Positive:
        return std::fabs(value);
    case CurveNetMathOp::Root:
        return std::sqrt(value);
    case CurveNetMathOp::Square:
        return value * value;
    case CurveNetMathOp::Inverse:
        return 1. / value;
    }

    return value;
}

double
CurveNetMath::combine(CurveNetMathCombine combine,
                      const std::vector<double>& values)
{
    double ret = values[0];

    switch (combine) {
    case CurveNetMathCombine::Off:
        break;
    case CurveNetMathCombine::Add:
    case CurveNetMathCombine::Average:
        for (std::size_t v = 1; v < values.size(); ++v) {
            ret += values[v];
        }
        if (combine == CurveNetMathCombine::Average) {
            ret /= (double)values.size();
        }
        break;
    case CurveNetMathCombine::Subtract:
        for (std::size_t v = 1; v < values.size(); ++v) {
            ret -= values[v];
        }
        break;
    case CurveNetMathCombine::Multiply:
        for (std::size_t v = 1; v < values.size(); ++v) {
            ret *= values[v];
        }
        break;
    case CurveNetMathCombine::Divide:
        for (std::size_t v = 1; v < values.size(); ++v) {
            ret /= values[v];
        }
        break;
    case CurveNetMathCombine::Minimum:
        for (std::size_t v = 1; v < values.size(); ++v) {
            ret = std::min(ret, values[v]);
        }
        break;
    case CurveNetMathCombine::Maximum:
        for (std::size_t v = 1; v < values.size(); ++v) {
            ret = std::max(ret, values[v]);
        }
        break;
    case CurveNetMathCombine::Length:
        ret = 0.;
        for (double value : values) {
            ret += value * value;
        }
        ret = std::sqrt(ret);
        break;
    }

    return ret;
} // CurveNetMath::combine

CurveNetDemand
CurveNetMath::inputDemand(const CurveNetDemand& output,
                          int input,
                          const CurveNetDemandContext& context) const
{
    (void)input;

    return CurveNetOperator::withInterval(output, context);
}

bool
CurveNetMath::cook(const CurveNetCookContext& context,
                   CurveNetSampleSet* out,
                   std::string* error)
{
    double preOp = 0., postOp = 0., combineCurves = 0., combineInputs = 0., matchBy = 0., matchFailure = 0., alignIndex = 0., rateIndex = 0.;
    const std::pair<const char*, double*> wholeCook[] = {
        { kCurveNetMathParamPreOp, &preOp },
        { kCurveNetMathParamPostOp, &postOp },
        { kCurveNetMathParamCombineCurves, &combineCurves },
        { kCurveNetMathParamCombineInputs, &combineInputs },
        { kCurveNetMathParamMatchBy, &matchBy },
        { kCurveNetMathParamMatchFailure, &matchFailure },
        { kCurveNetAlignParamAlign, &alignIndex },
        { kCurveNetOperatorParamRateMatch, &rateIndex },
    };
    for (const std::pair<const char*, double*>& read : wholeCook) {
        if (!readValue(read.first, read.second, error)) {
            return false;
        }
    }
    std::string scope;
    if (!readText(kCurveNetOperatorParamScope, &scope, error)) {
        return false;
    }
    MathSettings settings;
    settings.preOp = (CurveNetMathOp)std::clamp((int)preOp, 0, (int)CurveNetMathOp::Inverse);
    settings.postOp = (CurveNetMathOp)std::clamp((int)postOp, 0, (int)CurveNetMathOp::Inverse);
    settings.combineCurves = (CurveNetMathCombine)std::clamp((int)combineCurves, 0, (int)CurveNetMathCombine::Length);
    settings.combineInputs = (CurveNetMathCombine)std::clamp((int)combineInputs, 0, (int)CurveNetMathCombine::Length);
    settings.matchBy = (CurveNetMathMatchBy)std::clamp((int)matchBy, 0, (int)CurveNetMathMatchBy::CurveNumber);
    settings.align = alignFromChoice(alignIndex);
    settings.rateMatch = CurveNetOperator::rateMatchFromChoice(rateIndex);
    const CurveNetMathMatchFailure failureMode = (CurveNetMathMatchFailure)std::clamp((int)matchFailure, 0, (int)CurveNetMathMatchFailure::Ignore);

    const std::vector<CurveNetSampleSetConstPtr> inputs = CurveNetOperator::inputsByPort(context, getPorts(), kCurveNetMathInputCount);
    std::vector<std::string> failures;
    const std::vector<MathPlan> plans = planMath(inputs, scope, settings, &failures);
    if (!failures.empty()) {
        if (failureMode == CurveNetMathMatchFailure::Error) {
            *error = failures[0];

            return false;
        }
        if (failureMode == CurveNetMathMatchFailure::Warning) {
            for (const std::string& failure : failures) {
                context.addWarning(failure);
            }
        }
    }

    const std::pair<const char*, int> paramReads[] = {
        { kCurveNetMathParamPreAdd, 0 },
        { kCurveNetMathParamMultiply, 0 },
        { kCurveNetMathParamPostAdd, 0 },
        { kCurveNetMathParamFromRange, 0 },
        { kCurveNetMathParamFromRange, 1 },
        { kCurveNetMathParamToRange, 0 },
        { kCurveNetMathParamToRange, 1 },
    };
    std::vector<SampledParam> paramTemplate;
    for (const std::pair<const char*, int>& read : paramReads) {
        SampledParam param;
        param.knob = getAttributeKnob(read.first);
        param.dimension = read.second;
        paramTemplate.push_back(param);
    }

    std::vector<CurveNetDescription> descriptions(plans.size());
    std::vector<std::string> errors(plans.size()), warnings(plans.size());
    std::atomic<bool> stopped(false);
    CurveNetGenerator::forEachCurve(plans.size(), [&](std::size_t p) {
        const MathPlan& plan = plans[p];
        CurveNetDescription& description = descriptions[p];
        if (stopped.load()) {
            return;
        }
        if (plan.passThrough) {
            if (!CurveNetOperator::describe(context, *plan.passThrough, &description)) {
                stopped = true;
            }

            return;
        }
        std::vector<SampledCurvePtr> curves;
        for (const std::vector<SampledCurvePtr>& group : plan.groups) {
            curves.insert(curves.end(), group.begin(), group.end());
        }
        CurveNetAlignment aligned;
        if (!alignInputs(curves, settings.align, settings.rateMatch, &aligned, &errors[p], &context.settings())) {
            stopped = true;

            return;
        }
        description = aligned.describeCurve(0);
        description.name = plan.name;
        CurveNetOperator::applyCurvePage(context.settings(), &description);

        CurveNetCookSettings frame = context.settings();
        frame.startFrame = aligned.startFrame;
        frame.sampleRate = aligned.sampleRate;
        frame.sampleStride = aligned.sampleStride;
        frame.fps = aligned.fps;
        frame.sampleCount = aligned.sampleCount;
        frame.endFrame = aligned.frame(aligned.sampleCount - 1);
        const CurveNetCookContext frameContext = context.withSettings(frame);
        std::vector<SampledParam> params = paramTemplate;
        for (SampledParam& param : params) {
            if (!CurveNetNode::sampleKnob(frameContext, param.knob, param.dimension, &param.values, &errors[p])) {
                stopped = true;

                return;
            }
        }
        const CurveNetKnobValues& preAdd = params[0].values;
        const CurveNetKnobValues& multiply = params[1].values;
        const CurveNetKnobValues& postAdd = params[2].values;
        const CurveNetKnobValues& fromLow = params[3].values;
        const CurveNetKnobValues& fromHigh = params[4].values;
        const CurveNetKnobValues& toLow = params[5].values;
        const CurveNetKnobValues& toHigh = params[6].values;

        description.samples.resize(aligned.sampleCount);
        std::vector<double> curveValues, groupValues(plan.groups.size());
        bool nonFinite = false;
        for (std::size_t i = 0; i < aligned.sampleCount; ++i) {
            if ((i % kCurveNetCookCancelInterval == 0) && (stopped.load() || context.isCancelled())) {
                stopped = true;

                return;
            }
            std::size_t index = 0;
            for (std::size_t g = 0; g < plan.groups.size(); ++g) {
                curveValues.resize(plan.groups[g].size());
                for (double& value : curveValues) {
                    value = applyOp(settings.preOp, aligned.curves[index++].sample(i));
                }
                groupValues[g] = combine(settings.combineCurves, curveValues);
            }
            double value = applyOp(settings.postOp, combine(settings.combineInputs, groupValues));
            // Adding a zero would turn -0 into +0, so an identity step is skipped to keep values exact.
            if (preAdd[i] != 0.) {
                value += preAdd[i];
            }
            value *= multiply[i];
            if (postAdd[i] != 0.) {
                value += postAdd[i];
            }
            if ((fromLow[i] != toLow[i]) || (fromHigh[i] != toHigh[i])) {
                if (fromLow[i] == fromHigh[i]) {
                    errors[p] = "From Range runs from " + std::to_string(fromLow[i]) + " to the same value, so it cannot be mapped onto To Range";
                    stopped = true;

                    return;
                }
                value = toLow[i] + (value - fromLow[i]) * (toHigh[i] - toLow[i]) / (fromHigh[i] - fromLow[i]);
            }
            if (!std::isfinite(value)) {
                value = description.defaultValue;
                nonFinite = true;
            }
            description.samples[i] = value;
        }
        if (nonFinite) {
            warnings[p] = "The curve " + plan.name + " has values that are not finite numbers, from a division by zero or the root "
                                                     "of a negative number, and takes its default value there";
        }
    });
    for (const std::string& message : errors) {
        if (!message.empty()) {
            *error = message;

            return false;
        }
    }
    if (stopped.load() || context.isCancelled()) {
        return false;
    }
    for (const std::string& warning : warnings) {
        if (!warning.empty()) {
            context.addWarning(warning);
        }
    }
    for (CurveNetDescription& description : descriptions) {
        if (!out->addCurve(std::move(description), error)) {
            return false;
        }
    }

    return true;
} // CurveNetMath::cook

void
registerCurveNetMathPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(mathLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
