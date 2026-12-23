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

#include "PyroFieldWrangle.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <string>

#include "Engine/AppManager.h"
#include "Engine/Geo/Pyro/PyroFieldKernel.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::size_t kMaxCompiled = 16;

bool
isBlank(const std::string& s)
{
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isspace(c); });
}

std::string
compileKey(const std::string& snippet,
           const PyroFieldKernelLayout& layout,
           const GeoKernelParameters& parameters)
{
    std::string key = layout.key();
    for (const auto& p : parameters) {
        key += '\n';
        key += p.first;
        key += ':';
        key += std::to_string(int(p.second.kind));
    }
    key += '\0';
    key += snippet;

    return key;
}

std::string
compileErrorText(const KernelCompileError& error)
{
    return "line " + std::to_string(error.line) + ", column " + std::to_string(error.column) + ": " + error.message;
}

class PyroFieldWrangleStep
    : public PyroMicrosolverStep {
public:
    PyroFieldWrangleStep(std::shared_ptr<const KernelProgram> program,
                         GeoKernelParameters parameters,
                         PyroSideInputTilesConstPtr side,
                         double frame,
                         double time,
                         std::string name)
        : _program(std::move(program))
        , _parameters(std::move(parameters))
        , _side(std::move(side))
        , _frame(frame)
        , _time(time)
        , _name(std::move(name))
        , _written(pyroFieldKernelWrittenFields(*_program))
        , _writesVelocity(pyroFieldKernelWritesVelocity(*_program))
    {
    }

    virtual std::vector<PyroResidentField> residentFields() const OVERRIDE FINAL
    {
        return _written;
    }

    virtual bool writesVelocity() const OVERRIDE FINAL
    {
        return _writesVelocity;
    }

    virtual bool gpuRuns(std::string* why) const OVERRIDE FINAL
    {
        if (why) {
            *why = "a field wrangle runs on the CPU";
        }

        return false;
    }

    virtual void applyCpu(SparseTileField& field,
                          const PyroSubstep& sub) const OVERRIDE FINAL
    {
        PyroFieldKernelRunOptions options;
        options.frame = _frame;
        options.time = _time;
        options.timeInc = sub.dt;
        options.parameters = &_parameters;
        options.side = _side ? &_side->field() : nullptr;
        const KernelRunResult result = pyroFieldKernelRun(*_program, field, options);
        if (result.status == KernelRunStatus::eFailed) {
            throw std::runtime_error(_name + ": " + result.error);
        }
    }

private:
    std::shared_ptr<const KernelProgram> _program;
    GeoKernelParameters _parameters;
    PyroSideInputTilesConstPtr _side;
    double _frame;
    double _time;
    std::string _name;
    std::vector<PyroResidentField> _written;
    bool _writesVelocity;
};

} // namespace

PyroFieldWrangle::PyroFieldWrangle(NodePtr node)
    : PyroMicrosolverNode(node)
{
}

PyroFieldWrangle::~PyroFieldWrangle()
{
}

const NodeSpec*
PyroFieldWrangle::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

std::vector<int>
PyroFieldWrangle::sideInputs() const
{
    return { kPyroFieldWrangleSideInput };
}

void
PyroFieldWrangle::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoAddStringKnob(this, page, tr("Group").toStdString(), kPyroFieldWrangleParamGroup,
                              tr("The simulation's fields the snippet binds, by name: space-separated globs, ^ in front of "
                                 "one to leave out what it matches. * or blank binds every one. The snippet reads a field "
                                 "left out as 0 and cannot write it.")
                                  .toStdString(),
                              "*");

    KnobStringPtr snippet = createKnob<KnobString>(tr("Snippet").toStdString());
    snippet->setName(kPyroFieldWrangleParamSnippet);
    snippet->setAsMultiLine();
    snippet->setHintToolTip(tr("The geometry kernel language code to run once per active voxel each substep. @name reads "
                               "and writes the field with that name at the voxel's centre, @vel included; @P is the "
                               "voxel's centre, @ix @iy @iz its index, @Time the simulated seconds and @TimeInc the "
                               "substep's length. volumesample(0, \"name\", pos) reads a field anywhere, "
                               "volumesample(1, \"name\", pos) a volume of Side Input. Writing a field the simulation "
                               "lacks adds it. An empty snippet does nothing.")
                                .toStdString());
    snippet->setAnimationEnabled(false);
    page->addKnob(snippet);
    _snippet = snippet;

    _writableFields = geoAddStringKnob(this, page, tr("Writable Fields").toStdString(), kPyroFieldWrangleParamWritableFields,
                                       tr("The fields the snippet may write, by name, as for Group. Writing any other field "
                                          "is a compile error; reading is always allowed.")
                                           .toStdString(),
                                       "*");

    KnobButtonPtr createParameters = createKnob<KnobButton>(tr("Create Parameters").toStdString());
    createParameters->setName(kPyroFieldWrangleParamCreateParameters);
    createParameters->setHintToolTip(tr("Add a user parameter for each name the snippet reads with ch, chf, chi, chv, chs "
                                        "or chramp that the node does not have yet: a float for ch and chf, an integer "
                                        "for chi, a 3D float for chv, a string for chs and a curve for chramp.")
                                         .toStdString());
    page->addKnob(createParameters);
    _createParameters = createParameters;
}

bool
PyroFieldWrangle::knobChanged(KnobI* k,
                              ValueChangedReasonEnum /*reason*/,
                              ViewSpec /*view*/,
                              double /*time*/,
                              bool /*originatedFromMainThread*/)
{
    if (k && (k == _createParameters.lock().get())) {
        createParameters();

        return true;
    }

    return false;
}

std::vector<std::string>
PyroFieldWrangle::createParameters()
{
    KnobStringPtr snippet = _snippet.lock();

    return snippet ? geoWrangleCreateParameters(*this, snippet->getValue()) : std::vector<std::string>();
}

std::shared_ptr<const PyroFieldWrangle::Compiled>
PyroFieldWrangle::compile(const std::string& snippet,
                          const PyroFieldKernelLayout& layout,
                          const GeoKernelParameters& parameters) const
{
    const std::string key = compileKey(snippet, layout, parameters);
    {
        std::lock_guard<std::mutex> lock(_compiledLock);
        for (const auto& entry : _compiled) {
            if (entry.first == key) {
                return entry.second;
            }
        }
    }

    std::shared_ptr<Compiled> compiled = std::make_shared<Compiled>();
    if (geoWrangleCheckParameterNames(*this, snippet, parameters, &compiled->error)) {
        const PyroFieldKernelBinding binding(layout, &parameters);
        std::shared_ptr<KernelProgram> program = std::make_shared<KernelProgram>();
        if (kernelCompile(snippet, binding, *program, compiled->error)) {
            compiled->program = std::move(program);
        }
    }

    std::lock_guard<std::mutex> lock(_compiledLock);
    if (_compiled.size() >= kMaxCompiled) {
        _compiled.erase(_compiled.begin());
    }
    _compiled.emplace_back(key, compiled);

    return compiled;
}

// makeStep() is const so that the solver can call it on a shared node, but the message is the
// node's own state, as it is for any render.
void
PyroFieldWrangle::postError(const std::string& message) const
{
    const_cast<PyroFieldWrangle*>(this)->setPersistentMessage(eMessageTypeError, message);
    _errorPosted.store(true, std::memory_order_relaxed);
}

void
PyroFieldWrangle::clearError() const
{
    if (_errorPosted.exchange(false, std::memory_order_relaxed)) {
        const_cast<PyroFieldWrangle*>(this)->clearPersistentMessage(false);
    }
}

PyroMicrosolverStepConstPtr
PyroFieldWrangle::makeStep(double substepTime,
                           ViewIdx view,
                           const PyroMicrosolverInputs& inputs) const
{
    const std::string snippet = geoKnobValueAt<std::string>(_snippet, std::string(), substepTime, view);
    if (isBlank(snippet)) {
        clearError();

        return PyroMicrosolverStepConstPtr();
    }
    const std::string group = geoKnobValueAt<std::string>(_group, std::string("*"), substepTime, view);
    const std::string writable = geoKnobValueAt<std::string>(_writableFields, std::string("*"), substepTime, view);
    PyroFieldKernelLayout layout;
    if (inputs.field) {
        layout = pyroFieldKernelLayout(*inputs.field, group, writable);
    } else {
        layout.group = group;
        layout.writable = writable;
    }
    GeoKernelParameters parameters = geoWrangleReadParameters(*this, substepTime, view);
    const std::shared_ptr<const Compiled> compiled = compile(snippet, layout, parameters);
    if (!compiled->program) {
        const std::string message = compileErrorText(compiled->error);
        postError(message);

        throw std::runtime_error(message);
    }
    clearError();

    PyroSideInputTilesConstPtr side;
    if ((std::size_t)kPyroFieldWrangleSideInput < inputs.tiles.size()) {
        side = inputs.tiles[(std::size_t)kPyroFieldWrangleSideInput];
    }

    return std::make_shared<PyroFieldWrangleStep>(compiled->program, std::move(parameters), std::move(side), substepTime,
                                                  substepTime * inputs.secondsPerFrame, getScriptName_mt_safe());
}

NATRON_NAMESPACE_EXIT
