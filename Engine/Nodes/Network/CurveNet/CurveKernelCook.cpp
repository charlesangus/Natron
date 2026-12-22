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

#include "CurveKernelCook.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Curve.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/Kernel/KernelRunner.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

// Enough for every expression of an Expression node, with room for edits in between.
const std::size_t kMaxCompiledKept = 16;

std::string
compileKey(const std::string& source,
           const CurveKernelParameters& parameters)
{
    std::string key;
    for (const auto& p : parameters) {
        key += p.first;
        key += ':';
        key += std::to_string(int(p.second.kind));
        key += '\n';
    }
    key += '\0';
    key += source;

    return key;
}

bool
checkParameterNames(const KnobHolder& holder,
                    const std::string& source,
                    const CurveKernelParameters& parameters,
                    KernelCompileError* error)
{
    for (const GeoWrangleParameterCall& call : geoWrangleParameterCalls(source)) {
        if (parameters.count(call.name)) {
            continue;
        }
        std::string problem = geoWrangleParameterNameProblem(holder, call.name);
        if (!problem.empty()) {
            *error = KernelCompileError { call.line, call.column, std::move(problem) };

            return false;
        }
    }

    return true;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

CurveKernelCook::CurveKernelCook() = default;

std::string
CurveKernelCook::compileErrorText(const KernelCompileError& error)
{
    return "line " + std::to_string(error.line) + ", column " + std::to_string(error.column) + ": " + error.message;
}

std::shared_ptr<const CurveKernelCook::Compiled>
CurveKernelCook::compile(const KnobHolder* holder,
                         const std::string& source,
                         const CurveKernelParameters& parameters) const
{
    const std::string key = compileKey(source, parameters);
    {
        std::lock_guard<std::mutex> lock(_compiledLock);
        const auto it = _compiled.find(key);
        if (it != _compiled.end()) {
            return it->second;
        }
    }

    std::shared_ptr<Compiled> compiled = std::make_shared<Compiled>();
    if (!holder || checkParameterNames(*holder, source, parameters, &compiled->error)) {
        const CurveKernelBinding binding(&parameters);
        std::shared_ptr<KernelProgram> program = std::make_shared<KernelProgram>();
        if (kernelCompile(source, binding, *program, compiled->error)) {
            compiled->program = std::move(program);
        }
    }

    std::lock_guard<std::mutex> lock(_compiledLock);
    if (_compiled.size() >= kMaxCompiledKept) {
        _compiled.clear();
    }
    _compiled[key] = compiled;

    return compiled;
}

bool
CurveKernelCook::sampleKnob(const CurveNetCookContext& context,
                            const CurveNetSampleSetConstPtr& input,
                            const std::string& scope,
                            const KnobIPtr& knob,
                            CurveKernelParameter* parameter,
                            std::string* error)
{
    parameter->perSample.clear();
    if (!knob) {
        *error = "A parameter is missing";

        return false;
    }
    const int dimensions = knob->getDimension();
    for (int c = 0; c < std::min(parameter->components, 3); ++c) {
        const int dimension = (dimensions == 1) ? 0 : c;
        if (dimension >= dimensions) {
            break;
        }
        const CurveNetOperator::KnobRead read = [&knob, dimension](const CurveNetCookContext& curveContext, CurveNetKnobValues* values, std::string* readError) {
            return CurveNetNode::sampleKnob(curveContext, knob, dimension, values, readError);
        };
        CurveNetOperator::CurveKnobValues values;
        if (!CurveNetOperator::sampleOverCurves(context, input, scope, read, &values, error)) {
            return false;
        }
        parameter->perSample.push_back(std::move(values));
    }

    return true;
}

std::vector<KnobIPtr>
CurveKernelCook::userKnobsOf(const KnobHolder& holder)
{
    std::vector<KnobIPtr> knobs;
    for (const KnobIPtr& knob : holder.getKnobs_mt_safe()) {
        if (knob && knob->isUserKnob()) {
            knobs.push_back(knob);
        }
    }

    return knobs;
}

CurveKernelParameters
CurveKernelCook::parameterKinds(const std::vector<KnobIPtr>& knobs)
{
    CurveKernelParameters parameters;
    for (const KnobIPtr& knob : knobs) {
        if (!knob) {
            continue;
        }
        CurveKernelParameter p;
        if (dynamic_cast<KnobParametric*>(knob.get())) {
            p.kind = CurveKernelParameterKind::eRamp;
        } else if (dynamic_cast<KnobString*>(knob.get())) {
            p.kind = CurveKernelParameterKind::eString;
        } else if (dynamic_cast<KnobDoubleBase*>(knob.get()) || dynamic_cast<KnobInt*>(knob.get())
                   || dynamic_cast<KnobChoice*>(knob.get()) || dynamic_cast<KnobBool*>(knob.get())) {
            p.components = std::min(knob->getDimension(), 3);
        } else {
            continue;
        }
        parameters[knob->getName()] = std::move(p);
    }

    return parameters;
}

bool
CurveKernelCook::readUserParameters(const std::vector<KnobIPtr>& knobs,
                                    const CurveNetCookContext& context,
                                    const CurveNetSampleSetConstPtr& input,
                                    const std::string& scope,
                                    CurveKernelParameters* parameters,
                                    std::string* error)
{
    const double frame = context.sampleFrame(0);
    for (const KnobIPtr& knob : knobs) {
        if (!knob) {
            continue;
        }
        CurveKernelParameter p;
        if (KnobParametric* ramp = dynamic_cast<KnobParametric*>(knob.get())) {
            CurvePtr curve = ramp->getParametricCurve(0);
            if (!curve) {
                continue;
            }
            // A copy, so that an edit during the cook does not race the run's threads.
            std::shared_ptr<const Curve> copy = curve->makeLockedCopy();
            p.kind = CurveKernelParameterKind::eRamp;
            p.ramp = [copy](double x) { return copy->getValueAt(x); };
        } else if (KnobString* string = dynamic_cast<KnobString*>(knob.get())) {
            p.kind = CurveKernelParameterKind::eString;
            p.string = string->getValueAtTime(frame, 0, ViewIdx(0));
        } else if (dynamic_cast<KnobDoubleBase*>(knob.get()) || dynamic_cast<KnobInt*>(knob.get())
                   || dynamic_cast<KnobChoice*>(knob.get()) || dynamic_cast<KnobBool*>(knob.get())) {
            p.components = std::min(knob->getDimension(), 3);
            if (!sampleKnob(context, input, scope, knob, &p, error)) {
                return false;
            }
        } else {
            continue;
        }
        (*parameters)[knob->getName()] = std::move(p);
    }

    return true;
}

bool
CurveKernelCook::cook(const CurveNetCookContext& context,
                      const CurveNetSampleSetConstPtr& input,
                      const CurveNetSampleSetConstPtr& second,
                      const std::string& scope,
                      const ProgramOf& programOf,
                      const CurveKernelParameters& parameters,
                      CurveNetSampleSet* out,
                      std::string* error)
{
    if (!input) {
        return !context.isCancelled();
    }
    const std::size_t count = input->curveCount();
    std::vector<std::string> names;
    names.reserve(count);
    for (std::size_t c = 0; c < count; ++c) {
        names.push_back(input->curve(c).name());
    }
    const std::vector<std::string> matched = matchCurveNames(scope, names);
    const std::set<std::string> scoped(matched.begin(), matched.end());

    std::vector<CurveNetDescription> descriptions(count);
    std::map<const KernelProgram*, std::vector<CurveKernelItem>> runs;
    for (std::size_t c = 0; c < count; ++c) {
        const CurveNetSampleSet::SampledCurve& curve = input->curve(c);
        if (!CurveNetOperator::describe(context, curve, &descriptions[c])) {
            return false;
        }
        if (!scoped.count(curve.name())) {
            continue;
        }
        const KernelProgram* program = programOf ? programOf(c) : nullptr;
        if (!program) {
            continue;
        }
        CurveNetOperator::applyCurvePage(context.settings(), &descriptions[c]);
        runs[program].push_back(CurveKernelItem { c, &descriptions[c] });
    }

    CurveKernelRunOptions options;
    options.aborted = [&context]() { return context.isCancelled(); };
    options.parameters = &parameters;
    for (const std::pair<const KernelProgram* const, std::vector<CurveKernelItem>>& run : runs) {
        const KernelRunResult result = curveKernelRun(*run.first, *input, second.get(), std::span<const CurveKernelItem>(run.second), options);
        if (result.status == KernelRunStatus::eAborted) {
            return false;
        }
        if (result.status == KernelRunStatus::eFailed) {
            *error = result.error;

            return false;
        }
    }
    if (context.isCancelled()) {
        return false;
    }
    for (std::size_t c = 0; c < count; ++c) {
        if (!out->addCurve(std::move(descriptions[c]), error)) {
            return false;
        }
    }

    return true;
}

NATRON_NAMESPACE_EXIT
