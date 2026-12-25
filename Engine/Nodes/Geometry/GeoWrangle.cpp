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

#include "GeoWrangle.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include <QCoreApplication>
#include <QMetaObject>
#include <QString>
#include <QThread>
#include <QtConcurrent/QtConcurrentRun>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Curve.h"
#include "Engine/Geo/GeoKernelGpuRunner.h"
#include "Engine/GeoDetail.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/GpuContext.h"
#endif
#include "Engine/Kernel/KernelParser.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/RenderContext.h"
#include "Engine/UndoRecorder.h"

NATRON_NAMESPACE_ENTER

namespace {

const GeoAttribClassEnum kRunOverClasses[] = {
    eGeoAttribClassPoint,
    eGeoAttribClassPrimitive,
    eGeoAttribClassVertex,
    eGeoAttribClassDetail,
};

bool
isBlank(const std::string& s)
{
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isspace(c); });
}

// "matrixSize" and "matrix_size" both read "Matrix Size".
std::string
readableLabel(const std::string& name)
{
    std::string label;
    bool startWord = true;
    for (std::size_t k = 0; k < name.size(); ++k) {
        const unsigned char c = (unsigned char)name[k];
        if (c == '_') {
            startWord = true;
            continue;
        }
        const bool upperAfterLower = std::isupper(c) && k > 0 && std::islower((unsigned char)name[k - 1]);
        if ((startWord || upperAfterLower) && !label.empty()) {
            label += ' ';
        }
        label += (startWord || upperAfterLower) ? char(std::toupper(c)) : char(c);
        startWord = false;
    }

    return label;
}

} // namespace

std::vector<GeoWrangleParameterCall>
geoWrangleParameterCalls(const std::string& source)
{
    static const std::set<std::string> readers = { "ch", "chf", "chi", "chv", "chs", "chramp" };
    std::vector<KernelToken> tokens;
    KernelCompileError error;
    // A malformed token ends the scan; the calls before it still count.
    kernelLex(source, tokens, error);

    std::vector<GeoWrangleParameterCall> calls;
    std::set<std::string> seen;
    for (std::size_t k = 0; k + 2 < tokens.size(); ++k) {
        const KernelToken& t = tokens[k];
        if (t.kind != KernelToken::Kind::eIdentifier || !readers.count(t.text)
            || !tokens[k + 1].isPunct("(") || tokens[k + 2].kind != KernelToken::Kind::eString) {
            continue;
        }
        const std::string& name = tokens[k + 2].text;
        if (name.empty() || !seen.insert(name).second) {
            continue;
        }
        calls.push_back(GeoWrangleParameterCall { name, t.text, tokens[k + 2].line, tokens[k + 2].column });
    }

    return calls;
}

std::vector<std::string>
geoWrangleCreateParameters(EffectInstance& effect,
                           const std::string& snippet)
{
    std::vector<GeoWrangleParameterCall> missing;
    for (const GeoWrangleParameterCall& call : geoWrangleParameterCalls(snippet)) {
        const KnobIPtr existing = effect.getKnobByName(call.name);
        if (!(existing && existing->isUserKnob()) && geoWrangleParameterNameProblem(effect, call.name).empty()) {
            missing.push_back(call);
        }
    }
    if (missing.empty()) {
        return {};
    }

    std::vector<std::string> added;
    {
        UndoStepGuard step(effect.getApp(), EffectInstance::tr("Create Parameters").toStdString());
        PythonUserKnobsUndoGuard undo(&effect);
        for (const GeoWrangleParameterCall& call : missing) {
            const std::string label = readableLabel(call.name);
            KnobIPtr knob;
            if (call.function == "chi") {
                knob = effect.createIntKnob(call.name, label, 1);
            } else if (call.function == "chv") {
                knob = effect.createDoubleKnob(call.name, label, 3);
            } else if (call.function == "chs") {
                knob = effect.createStringKnob(call.name, label);
            } else if (call.function == "chramp") {
                KnobParametricPtr ramp = effect.createParametricKnob(call.name, label, 1);
                if (ramp) {
                    // The curve list shows no knob label, only the name of each curve.
                    ramp->setDimensionName(0, label);
                    StatusEnum first = ramp->addControlPoint(eValueChangedReasonPluginEdited, 0, 0., 0., eKeyframeTypeLinear);
                    StatusEnum second = ramp->addControlPoint(eValueChangedReasonPluginEdited, 0, 1., 1., eKeyframeTypeLinear);
                    Q_UNUSED(first);
                    Q_UNUSED(second);
                    ramp->setDefaultCurvesFromCurves();
                }
                knob = ramp;
            } else {
                knob = effect.createDoubleKnob(call.name, label, 1);
            }
            if (!knob) {
                continue;
            }
            KnobPagePtr userPage = knob->getParentKnob() ? KnobPagePtr() : effect.getOrCreateUserPageKnob();
            if (userPage) {
                userPage->addKnob(knob);
            }
            added.push_back(call.name);
        }
        effect.recreateUserKnobs(true);
        // recreateUserKnobs() only declares the knobs to Python when a settings panel exists.
        if (NodePtr node = effect.getNode()) {
            node->declarePythonFields();
        }
    }

    return added;
}

std::string
geoWrangleParameterNameProblem(const KnobHolder& holder,
                               const std::string& name)
{
    const std::string friendly = NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(name);
    if (friendly != name) {
        return "'" + name + "' cannot name a parameter: a parameter name is letters, digits and underscores, such as '"
            + (friendly.empty() ? std::string("value") : friendly) + "'";
    }
    const KnobIPtr existing = holder.getKnobByName(name);
    if (existing && !existing->isUserKnob()) {
        return "'" + name + "' is the name of a built-in control of this node; give the parameter another name";
    }

    return std::string();
}

bool
geoWrangleCheckParameterNames(const KnobHolder& holder,
                              const std::string& snippet,
                              const GeoKernelParameters& parameters,
                              KernelCompileError* error)
{
    for (const GeoWrangleParameterCall& call : geoWrangleParameterCalls(snippet)) {
        if (parameters.count(call.name)) {
            continue;
        }
        std::string problem = geoWrangleParameterNameProblem(holder, call.name);
        if (!problem.empty()) {
            if (error) {
                *error = KernelCompileError { call.line, call.column, std::move(problem) };
            }

            return false;
        }
    }

    return true;
}

GeoKernelParameters
geoWrangleReadParameters(const KnobHolder& holder,
                         double time,
                         ViewIdx view)
{
    GeoKernelParameters parameters;
    for (const KnobIPtr& knob : holder.getKnobs_mt_safe()) {
        if (!knob || !knob->isUserKnob()) {
            continue;
        }
        GeoKernelParameter p;
        if (KnobParametric* ramp = dynamic_cast<KnobParametric*>(knob.get())) {
            CurvePtr curve = ramp->getParametricCurve(0);
            if (!curve) {
                continue;
            }
            // A copy, so a curve edit during the render does not race the worker threads.
            std::shared_ptr<const Curve> copy = curve->makeLockedCopy();
            p.kind = GeoKernelParameterKind::eRamp;
            p.ramp = [copy](double x) { return copy->getValueAt(x); };
        } else if (KnobDoubleBase* number = dynamic_cast<KnobDoubleBase*>(knob.get())) {
            p.components = std::min(number->getDimension(), 3);
            for (int d = 0; d < p.components; ++d) {
                p.values[std::size_t(d)] = number->getValueAtTime(time, d, view);
            }
        } else if (KnobInt* integer = dynamic_cast<KnobInt*>(knob.get())) {
            p.components = std::min(integer->getDimension(), 3);
            for (int d = 0; d < p.components; ++d) {
                p.values[std::size_t(d)] = integer->getValueAtTime(time, d, view);
            }
        } else if (KnobChoice* choice = dynamic_cast<KnobChoice*>(knob.get())) {
            p.values[0] = choice->getValueAtTime(time, 0, view);
        } else if (KnobBool* boolean = dynamic_cast<KnobBool*>(knob.get())) {
            p.values[0] = boolean->getValueAtTime(time, 0, view) ? 1. : 0.;
        } else if (KnobString* string = dynamic_cast<KnobString*>(knob.get())) {
            p.kind = GeoKernelParameterKind::eString;
            p.string = string->getValueAtTime(time, 0, view);
        } else {
            continue;
        }
        parameters.emplace(knob->getName(), std::move(p));
    }

    return parameters;
}

std::vector<std::string>
geoWrangleParameterNames(const KnobHolder& holder)
{
    std::vector<std::string> names;
    for (const KnobIPtr& knob : holder.getKnobs_mt_safe()) {
        if (!knob || !knob->isUserKnob()) {
            continue;
        }
        const KnobI* raw = knob.get();
        if (dynamic_cast<const KnobParametric*>(raw) || dynamic_cast<const KnobDoubleBase*>(raw) || dynamic_cast<const KnobInt*>(raw)
            || dynamic_cast<const KnobChoice*>(raw) || dynamic_cast<const KnobBool*>(raw) || dynamic_cast<const KnobString*>(raw)) {
            names.push_back(knob->getName());
        }
    }

    return names;
}

GeoWrangle::GeoWrangle(NodePtr node)
    : NativeEffectBase(node)
    , _cookError(this, [this]() { return captureCompile(); })
{
}

GeoWrangle::~GeoWrangle()
{
}

const NodeSpec*
GeoWrangle::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoWrangle::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobChoicePtr runOver = createKnob<KnobChoice>(tr("Run Over").toStdString());
    runOver->setName(kGeoWrangleParamRunOver);
    runOver->setHintToolTip(tr("What the snippet runs once for: each point, each primitive, each vertex, or the "
                               "geometry as a whole. @name attributes read and write that class.")
                                .toStdString());
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("points", tr("Points").toStdString(), tr("Run once per point.").toStdString()));
    options.push_back(ChoiceOption("primitives", tr("Primitives").toStdString(), tr("Run once per primitive.").toStdString()));
    options.push_back(ChoiceOption("vertices", tr("Vertices").toStdString(), tr("Run once per vertex.").toStdString()));
    options.push_back(ChoiceOption("detail", tr("Detail").toStdString(), tr("Run once for the whole geometry.").toStdString()));
    runOver->populateChoices(options);
    runOver->setDefaultValue(0);
    runOver->setAnimationEnabled(false);
    runOver->setSecret(runsOverPointsOnly());
    page->addKnob(runOver);
    _runOver = runOver;

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoWrangleParamGroup);
    group->setHintToolTip(tr("When set, the snippet runs only for the members of this group of the Run Over class; "
                             "the others pass through unchanged. Ignored when running over the detail.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    KnobStringPtr snippet = createKnob<KnobString>(tr("Snippet").toStdString());
    snippet->setName(kGeoWrangleParamSnippet);
    snippet->setAsKernelCode(kernelContextId());
    snippet->setHintToolTip(tr("The geometry kernel language code to run. An empty snippet passes the input through.")
                                .toStdString());
    snippet->setAnimationEnabled(false);
    snippet->setDefaultValue(defaultSnippet());
    page->addKnob(snippet);
    _snippet = snippet;

    KnobButtonPtr createParameters = createKnob<KnobButton>(tr("Create Parameters").toStdString());
    createParameters->setName(kGeoWrangleParamCreateParameters);
    createParameters->setHintToolTip(tr("Add a user parameter for each name the snippet reads with ch, chf, chi, chv, chs "
                                        "or chramp that the node does not have yet: a float for ch and chf, an integer "
                                        "for chi, a 3D float for chv, a string for chs and a curve for chramp.")
                                         .toStdString());
    page->addKnob(createParameters);
    _createParameters = createParameters;
}

bool
GeoWrangle::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    if (k && (k == _createParameters.lock().get())) {
        createParameters();

        return true;
    }
    _cook.noteEdit();
    if (k && (k == _snippet.lock().get())) {
        invalidateRenderContextReads();
    }

    return false;
}

RenderContextReadSet
GeoWrangle::getExtraContextReads() const
{
    RenderContextReadSet reads;
    KnobStringPtr snippet = _snippet.lock();

    // A text match rather than a compile: it may read loop.dt when it does not, never the reverse.
    if (snippet && (snippet->getValue().find("TimeInc") != std::string::npos)) {
        reads.add(RenderContextName::loop("dt"));
    }

    return reads;
}

std::vector<std::string>
GeoWrangle::createParameters()
{
    KnobStringPtr snippet = _snippet.lock();

    return snippet ? geoWrangleCreateParameters(*this, snippet->getValue()) : std::vector<std::string>();
}

GeoAttribClassEnum
GeoWrangle::runOver() const
{
    if (runsOverPointsOnly()) {
        return eGeoAttribClassPoint;
    }
    KnobChoicePtr knob = _runOver.lock();
    const int index = knob ? knob->getValue() : 0;

    return index >= 0 && index < int(std::size(kRunOverClasses)) ? kRunOverClasses[index] : eGeoAttribClassPoint;
}

std::shared_ptr<const GeoKernelCook::Compiled>
GeoWrangle::setupKernel(double time,
                        ViewIdx view,
                        KernelSetup* setup) const
{
    KnobStringPtr snippetKnob = _snippet.lock();
    const std::string snippet = snippetKnob ? snippetKnob->getValue() : std::string();
    setup->blank = isBlank(snippet);
    setup->runOver = runOver();
    setup->parameters = geoWrangleReadParameters(*this, time, view);

    const std::shared_ptr<const GeoKernelCook::Compiled> compiled = _cook.compile(this, snippet, setup->runOver, setup->parameters);
    setup->program = compiled->program;
    setup->compileError = compiled->program ? std::string() : GeoKernelCook::compileErrorText(compiled->error);

    KnobStringPtr groupKnob = _group.lock();
    GeoKernelCook::fillRunOptions(*this, time, setup->runOver, groupKnob ? groupKnob->getValue() : std::string(), setup->parameters, &setup->options);

    return compiled;
}

void
GeoWrangle::kernelSetup(double time,
                        ViewIdx view,
                        KernelSetup* setup) const
{
    (void)setupKernel(time, view, setup);
}

bool
GeoWrangle::diagnoseKernelSource(const std::string& source,
                                 KernelCompileError& error) const
{
    // The geometry binding never looks at the input's data, so no cooked input is needed, and
    // compiling outside _cook leaves its cached program as the cook made it.
    const GeoKernelParameters parameters = geoWrangleReadParameters(*this, getCurrentTime(), ViewIdx(0));
    if (!geoWrangleCheckParameterNames(*this, source, parameters, &error)) {
        return false;
    }
    const GeoKernelBinding binding(runOver(), &parameters);
    KernelProgram program;

    return kernelCompile(source, binding, program, error);
}

std::vector<KernelInputAttribute>
geoDetailInputAttributes(const GeoDetail& detail)
{
    static constexpr std::array<std::pair<GeoAttribClassEnum, KernelAttributeClass>, kGeoAttribClassCount> kClasses = { {
        { eGeoAttribClassPoint, KernelAttributeClass::ePoint },
        { eGeoAttribClassPrimitive, KernelAttributeClass::ePrimitive },
        { eGeoAttribClassVertex, KernelAttributeClass::eVertex },
        { eGeoAttribClassDetail, KernelAttributeClass::eDetail },
    } };
    std::vector<KernelInputAttribute> table;
    for (const auto& [cls, kernelClass] : kClasses) {
        for (std::size_t i = 0; i < detail.attributeCount(cls); ++i) {
            const GeoAttribute& attribute = detail.attribute(cls, i);
            KernelBaseType base = KernelBaseType::eVoid;
            switch (attribute.storage()) {
            case eGeoStorageString:
                base = KernelBaseType::eString;
                break;
            case eGeoStorageDict:
                break;
            case eGeoStorageInt32:
            case eGeoStorageInt64:
                base = attribute.tupleSize() == 1 ? KernelBaseType::eInt : KernelBaseType::eVoid;
                break;
            case eGeoStorageFloat32:
            case eGeoStorageFloat64:
                switch (attribute.tupleSize()) {
                case 1:
                    base = KernelBaseType::eFloat;
                    break;
                case 2:
                    base = KernelBaseType::eVector2;
                    break;
                case 3:
                    base = KernelBaseType::eVector;
                    break;
                case 4:
                    base = KernelBaseType::eVector4;
                    break;
                case 9:
                    base = KernelBaseType::eMatrix3;
                    break;
                case 16:
                    base = KernelBaseType::eMatrix;
                    break;
                default:
                    break;
                }
                break;
            }
            if (base == KernelBaseType::eVoid) {
                continue;
            }
            table.push_back({ attribute.name(), KernelType(base, attribute.isArray()), kernelClass });
        }
    }

    return table;
}

std::vector<KernelInputAttribute>
GeoWrangle::kernelInputAttributes(int input) const
{
    if (input < 0 || input >= int(_inputAttributes.size())) {
        return std::vector<KernelInputAttribute>();
    }
    std::lock_guard<std::mutex> lock(_inputAttributesLock);

    return _inputAttributes[std::size_t(input)];
}

std::vector<std::string>
GeoWrangle::kernelParameterNames() const
{
    return geoWrangleParameterNames(*this);
}

Route
GeoWrangle::route(double time,
                  ViewIdx /*view*/)
{
    KnobStringPtr snippet = _snippet.lock();
    if (snippet && !isBlank(snippet->getValue())) {
        return Route::none();
    }
    // The pass-through does not cook, so an older input's table would otherwise outlive it.
    recordInputAttributes(nullptr, nullptr);
    // renderGeometry(), which clears a compile error once the snippet compiles, does not run.
    _cookError.forget();
    clearPersistentMessage(false);

    return Route::input(0, time);
}

StatusEnum
GeoWrangle::getPreferredMetadataAt(double time,
                                   ViewIdx view,
                                   NodeMetadata& metadata)
{
    KnobStringPtr snippet = _snippet.lock();
    if (!snippet) {
        return eStatusOK;
    }
    const std::string source = snippet->getValue();
    if (isBlank(source)) {
        return eStatusOK;
    }
    // @Frame and @Time change the output every frame with nothing animated.
    const std::shared_ptr<const GeoKernelCook::Compiled> compiled = _cook.compile(this, source, runOver(), geoWrangleReadParameters(*this, time, view));
    if (compiled->program && geoKernelReadsTime(*compiled->program)) {
        metadata.setIsFrameVarying(true);
    }

    return eStatusOK;
}

StatusEnum
GeoWrangle::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    KernelSetup setup;
    const std::shared_ptr<const GeoKernelCook::Compiled> compiled = setupKernel(args.time, args.view, &setup);
    const GeoAttribClassEnum cls = setup.runOver;
    const GeoDetailConstPtr source = args.getInputDetail(0);
    const GeoDetailConstPtr second = args.getInputDetail(1);
    // Recorded before the compile check so completion still sees the input while the snippet is broken.
    recordInputAttributes(source.get(), second.get());
    if (!compiled->program) {
        const std::string message = setup.compileError;
        _cookError.post(message, true, getContextFreeRenderHash());
        *errorMessage = message;

        return eStatusFailed;
    }

    const GeoDetail empty;
    const std::array<const GeoDetail*, 2> inputs = { source ? source.get() : &empty, second.get() };

    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    GeoKernelCook::RunContext context;
    context.render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    context.nodeAborted = [this]() { return aborted(); };
    const GeoKernelCook::Outcome outcome = _cook.run(*compiled, cls, std::span<const GeoDetail* const>(inputs), setup.options, context);
    if (outcome.status == GeoKernelCook::Status::eAborted) {
        return eStatusFailed;
    }
    if (outcome.status == GeoKernelCook::Status::eFailed) {
        _cookError.post(outcome.error, false, getContextFreeRenderHash());
        *errorMessage = outcome.error;

        return eStatusFailed;
    }

    _cookError.forget();
    if (outcome.fallback.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeInfo, "Ran on the CPU: " + outcome.fallback);
    }
    *outputDetail = outcome.detail;

    return eStatusOK;
}

void
GeoWrangle::recordFirstInputAttributes(const GeoDetail& first) const
{
    std::vector<KernelInputAttribute> table = geoDetailInputAttributes(first);
    std::lock_guard<std::mutex> lock(_inputAttributesLock);
    _inputAttributes[0] = std::move(table);
}

void
GeoWrangle::recordInputAttributes(const GeoDetail* first,
                                  const GeoDetail* second) const
{
    std::array<std::vector<KernelInputAttribute>, 2> table;
    if (first) {
        table[0] = geoDetailInputAttributes(*first);
    }
    if (second) {
        table[1] = geoDetailInputAttributes(*second);
    }
    std::lock_guard<std::mutex> lock(_inputAttributesLock);
    _inputAttributes = std::move(table);
}

GeoWrangleCookError::Compile
GeoWrangle::captureCompile() const
{
    KnobStringPtr snippetKnob = _snippet.lock();
    const std::string snippet = snippetKnob ? snippetKnob->getValue() : std::string();
    if (isBlank(snippet)) {
        return [](std::string* /*message*/) { return true; };
    }
    const GeoAttribClassEnum cls = runOver();
    const GeoKernelParameters parameters = geoWrangleReadParameters(*this, getCurrentTime(), ViewIdx(0));
    KernelCompileError error;
    if (!geoWrangleCheckParameterNames(*this, snippet, parameters, &error)) {
        const std::string text = GeoKernelCook::compileErrorText(error);

        return [text](std::string* message) {
            *message = text;

            return false;
        };
    }

    return [snippet, cls, parameters](std::string* message) {
        const GeoKernelBinding binding(cls, &parameters);
        KernelProgram program;
        KernelCompileError compileError;
        if (kernelCompile(snippet, binding, program, compileError)) {
            return true;
        }
        *message = GeoKernelCook::compileErrorText(compileError);

        return false;
    };
}

GeoWrangleCookError::GeoWrangleCookError(EffectInstance* effect,
                                         const Capture& capture)
    : _effect(effect)
    , _capture(capture)
{
}

void
GeoWrangleCookError::post(const std::string& message,
                          bool compileError,
                          U64 hash)
{
    std::lock_guard<std::recursive_mutex> lock(_lock);
    _text = message;
    _hash = hash;
    _posted = true;
    _compile = compileError;
    _effect->setPersistentMessage(eMessageTypeError, message);
}

void
GeoWrangleCookError::forget()
{
    std::lock_guard<std::recursive_mutex> lock(_lock);
    _text.clear();
    _hash = 0;
    _posted = false;
    _compile = false;
}

void
GeoWrangleCookError::takeBack()
{
    std::lock_guard<std::recursive_mutex> lock(_lock);
    if (!_posted) {
        return;
    }
    const std::string text = _text;
    forget();
    const NodePtr node = _effect->getNode();
    if (!node) {
        return;
    }
    QString shown;
    int type = 0;
    node->getPersistentMessage(&shown, &type, false);
    if ((type == (int)eMessageTypeError) && (shown == QString::fromUtf8(text.c_str()))) {
        _effect->clearPersistentMessage(false);
    }
}

void
GeoWrangleCookError::onNodeHashChanged()
{
    std::lock_guard<std::recursive_mutex> lock(_lock);
    if (!_posted) {
        return;
    }
    // Not the hash the effect was given: another thread may have recomputed it since. While it is
    // dirty, the recompute to come calls this again.
    U64 current = 0;
    const NodePtr node = _effect->getNode();
    if (!node || !node->getHashValueIfUpToDate(&current) || (current == _hash)) {
        return;
    }
    if (!_compile) {
        takeBack();

        return;
    }
    // Compiling here would read the user parameters in the middle of a hash recompute.
    if (!QCoreApplication::instance() || _refreshPending.exchange(true)) {
        return;
    }
    const std::weak_ptr<EffectInstance> weakEffect = _effect->shared_from_this();
    QMetaObject::invokeMethod(QCoreApplication::instance(), [weakEffect, this]() {
        const EffectInstancePtr effect = weakEffect.lock();
        if (!effect) {
            return;
        }
        _refreshPending.store(false);
        startRecheck(); }, Qt::QueuedConnection);
}

void
GeoWrangleCookError::startRecheck()
{
    if (_recheckRunning) {
        _recheckAgain = true;

        return;
    }
    const NodePtr node = _effect->getNode();
    const AppInstancePtr app = _effect->getApp();
    if (!node || !node->isActivated() || node->isBeingDestroyed() || !app || app->isQuitRequested()) {
        return;
    }
    U64 current = 0;
    if (!node->getHashValueIfUpToDate(&current)) {
        return;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(_lock);
        if (!_posted || !_compile || (current == _hash)) {
            return;
        }
    }
    // Read here, next to the hash: edits land on this thread, so the two describe the same state.
    const Compile compile = _capture();
    _recheckRunning = true;
    // A compile of a long snippet would stall the interface, so it runs on a worker, which holds
    // the effect only weakly so that its last reference never drops off the main thread.
    const std::weak_ptr<EffectInstance> weakEffect = _effect->shared_from_this();
    (void)QtConcurrent::run([weakEffect, this, current, compile]() {
        std::string message;
        const bool compiles = compile(&message);
        QCoreApplication* const application = QCoreApplication::instance();
        if (!application) {
            return;
        }
        QMetaObject::invokeMethod(application, [weakEffect, this, current, compiles, message]() {
            if (const EffectInstancePtr owner = weakEffect.lock()) {
                finishRecheck(current, compiles, message);
            } }, Qt::QueuedConnection);
    });
}

void
GeoWrangleCookError::finishRecheck(U64 hash,
                                   bool compiles,
                                   const std::string& message)
{
    _recheckRunning = false;
    applyRecheck(hash, compiles, message);
    if (_recheckAgain) {
        _recheckAgain = false;
        startRecheck();
    }
}

void
GeoWrangleCookError::applyRecheck(U64 hash,
                                  bool compiles,
                                  const std::string& message)
{
    // A verdict for a hash the node has moved on from is dropped; that move queued its own check.
    const NodePtr node = _effect->getNode();
    U64 current = 0;
    if (!node || node->isBeingDestroyed() || !node->getHashValueIfUpToDate(&current) || (current != hash)) {
        return;
    }
    std::lock_guard<std::recursive_mutex> lock(_lock);
    if (!_posted || !_compile || (_hash == hash)) {
        return;
    }
    if (compiles) {
        takeBack();
    } else {
        post(message, true, hash);
    }
}

void
GeoWrangle::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    _cookError.onNodeHashChanged();
}

NATRON_NAMESPACE_EXIT
