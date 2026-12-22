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

#include "CurveNetExpression.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include "Engine/Kernel/KernelLexer.h"
#include "Engine/Kernel/KernelTypes.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelBinding.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelCook.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kExpressionPage = "Controls";

// What an expression is wrapped in to make a snippet; errors are reported against the expression.
const std::string kSnippetHead = "@V = ";
const std::string kSnippetTail = "\n;";

std::string
expressionAttributeName(int index)
{
    return kCurveNetExpressionParamExpressionPrefix + std::to_string(index + 1);
}

NetworkNodeLayout
expressionLayout()
{
    NetworkNodeLayout layout;
    layout.pluginId = PLUGINID_CURVE_EXPRESSION;
    layout.label = "Expression";
    layout.description = "Sets every sample of each curve to a kernel expression of its value @V, its index @I, its frame "
                         "@Frame, its time @Time and the second input's curve of the same name @opinput1_V. The curves "
                         "take up to six expressions in turn. Kernel arithmetic is single precision: a sample an "
                         "expression changes comes out within float rounding of its result (about 7 significant "
                         "digits); a sample it leaves unchanged keeps its full precision.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetExpression.png";
    layout.category = "Kernels";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kExpressionPage };
    layout.searchAliases = { "kernel", "formula", "code" };
    layout.buildEffect = &CurveNetExpression::BuildEffect;
    const std::string page = kExpressionPage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetOperator::integerAttribute(kCurveNetExpressionParamCurvesPerExpression, page, 1, 1, 10,
                                           "How many curves in a row take the same expression before the next one is "
                                           "used, counting the curves in Scope in their order."),
        CurveNetOperator::integerAttribute(kCurveNetExpressionParamExpressionCount, page, 1, 1, kCurveNetExpressionMaxCount,
                                           "How many of the expressions are used, from Expression 1. After the last one "
                                           "the curves start again from Expression 1."),
    };
    for (int i = 0; i < kCurveNetExpressionMaxCount; ++i) {
        layout.attributes.push_back(CurveNetGenerator::curveNameAttribute(
            expressionAttributeName(i), page, "@V",
            "A kernel expression whose value every sample of its curves takes. It reads @V, @I, @C, @Frame, @Time, "
            "@NumSamples, @NumCurves, @opinput1_V, user parameters through ch and the curves of either input through "
            "curveSample and curveSampleAt. A blank expression leaves its curves as they are."));
    }
    CurveNetOperator::addInputAttributes(&layout, page, 2, 2);
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

bool
isBlank(const std::string& source)
{
    return std::all_of(source.begin(), source.end(), [](char c) { return std::isspace((unsigned char)c) != 0; });
}

// The compile error of expression index, placed in the expression rather than in its snippet.
std::string
expressionErrorText(int index,
                    KernelCompileError error)
{
    if (error.line == 1) {
        error.column = std::max(1, error.column - (int)kSnippetHead.size());
    }

    return "expression " + std::to_string(index + 1) + ": " + CurveKernelCook::compileErrorText(error);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetExpression::BuildEffect(NodePtr node)
{
    return new CurveNetExpression(node);
}

CurveNetExpression::CurveNetExpression(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetExpression::~CurveNetExpression()
{
}

void
CurveNetExpression::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetExpressionParamCurvesPerExpression);
    disableAnimation(kCurveNetExpressionParamExpressionCount);
    if (KnobInt* count = dynamic_cast<KnobInt*>(getAttributeKnob(kCurveNetExpressionParamExpressionCount).get())) {
        count->setMaximum(kCurveNetExpressionMaxCount);
    }
    for (int i = 0; i < kCurveNetExpressionMaxCount; ++i) {
        if (KnobString* expression = dynamic_cast<KnobString*>(getAttributeKnob(expressionAttributeName(i)).get())) {
            expression->setAsMultiLine();
        }
    }
    refreshExpressionsEnabled();
}

void
CurveNetExpression::onKnobsLoaded()
{
    CurveNetNode::onKnobsLoaded();
    refreshExpressionsEnabled();
}

bool
CurveNetExpression::knobChanged(KnobI* k,
                                ValueChangedReasonEnum reason,
                                ViewSpec view,
                                double time,
                                bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if (k == getAttributeKnob(kCurveNetExpressionParamExpressionCount).get()) {
        refreshExpressionsEnabled();

        return true;
    }

    return handled;
}

void
CurveNetExpression::refreshExpressionsEnabled()
{
    double count = 1.;
    if (!readValue(kCurveNetExpressionParamExpressionCount, &count, nullptr)) {
        return;
    }
    for (int i = 0; i < kCurveNetExpressionMaxCount; ++i) {
        setAttributeEnabled(expressionAttributeName(i).c_str(), i < (int)count);
    }
}

bool
CurveNetExpression::resolveCookSettings(CurveNetCookSettings* settings,
                                        std::string* error) const
{
    if (!CurveNetNode::resolveCookSettings(settings, error)) {
        return false;
    }
    double curvesPerExpression = 1., expressionCount = 1.;
    if (!readValue(kCurveNetExpressionParamCurvesPerExpression, &curvesPerExpression, error)
        || !readValue(kCurveNetExpressionParamExpressionCount, &expressionCount, error)) {
        return false;
    }
    std::shared_ptr<Setup> setup = std::make_shared<Setup>();
    setup->curvesPerExpression = std::max(1, (int)curvesPerExpression);
    const int count = std::clamp((int)expressionCount, 1, kCurveNetExpressionMaxCount);

    std::vector<std::string> snippets(count);
    std::set<std::string> names;
    for (int i = 0; i < count; ++i) {
        std::string expression;
        if (!readText(expressionAttributeName(i), &expression, error)) {
            return false;
        }
        if (isBlank(expression)) {
            continue;
        }
        snippets[i] = kSnippetHead + expression + kSnippetTail;
        for (const GeoWrangleParameterCall& call : geoWrangleParameterCalls(snippets[i])) {
            names.insert(call.name);
        }
    }
    for (const KnobIPtr& knob : CurveKernelCook::userKnobsOf(*this)) {
        if (names.count(knob->getName())) {
            setup->parameterKnobs.push_back(knob);
        }
    }
    const CurveKernelParameters kinds = CurveKernelCook::parameterKinds(setup->parameterKnobs);
    setup->compiled.resize(count);
    for (int i = 0; i < count; ++i) {
        if (!snippets[i].empty()) {
            setup->compiled[i] = _cook.compile(this, snippets[i], kinds);
        }
    }

    std::lock_guard<std::mutex> lock(_setupLock);
    _setup = std::move(setup);

    return true;
}

bool
CurveNetExpression::cook(const CurveNetCookContext& context,
                         CurveNetSampleSet* out,
                         std::string* error)
{
    std::shared_ptr<const Setup> setup;
    {
        std::lock_guard<std::mutex> lock(_setupLock);
        setup = _setup;
    }
    if (!setup || setup->compiled.empty()) {
        *error = "the expressions were not compiled before the cook";

        return false;
    }
    for (std::size_t i = 0; i < setup->compiled.size(); ++i) {
        const std::shared_ptr<const CurveKernelCook::Compiled>& compiled = setup->compiled[i];
        if (compiled && !compiled->program) {
            *error = expressionErrorText((int)i, compiled->error);

            return false;
        }
    }
    std::string scope;
    if (!readText(kCurveNetOperatorParamScope, &scope, error)) {
        return false;
    }
    const std::vector<CurveNetSampleSetConstPtr> inputs = CurveNetOperator::inputsByPort(context, getPorts(), 2);
    const CurveNetSampleSetConstPtr& input = inputs[0];
    if (!input) {
        return !context.isCancelled();
    }

    // Curve c of the input takes the expression of its place among the curves in scope.
    std::vector<std::string> names;
    names.reserve(input->curveCount());
    for (std::size_t c = 0; c < input->curveCount(); ++c) {
        names.push_back(input->curve(c).name());
    }
    const std::vector<std::string> matched = matchCurveNames(scope, names);
    const std::set<std::string> scoped(matched.begin(), matched.end());
    std::vector<const KernelProgram*> programs(names.size(), nullptr);
    std::size_t rank = 0;
    for (std::size_t c = 0; c < names.size(); ++c) {
        if (!scoped.count(names[c])) {
            continue;
        }
        const std::size_t expression = (rank / (std::size_t)setup->curvesPerExpression) % setup->compiled.size();
        const std::shared_ptr<const CurveKernelCook::Compiled>& compiled = setup->compiled[expression];
        programs[c] = compiled ? compiled->program.get() : nullptr;
        ++rank;
    }

    CurveKernelParameters parameters;
    if (!CurveKernelCook::readUserParameters(setup->parameterKnobs, context, input, scope, &parameters, error)) {
        return false;
    }

    return CurveKernelCook::cook(context, input, inputs[1], scope, [&programs](std::size_t c) { return c < programs.size() ? programs[c] : nullptr; }, parameters, out, error);
}

void
registerCurveNetExpressionPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(expressionLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
