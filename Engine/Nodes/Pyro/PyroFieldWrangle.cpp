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
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "Engine/AppManager.h"
#include "Engine/Geo/Pyro/PyroFieldKernel.h"
#include "Engine/Geo/Pyro/PyroFieldKernelGpu.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/GeoKernelGpuRunner.h"
#include "Engine/GpuContext.h"
#endif

NATRON_NAMESPACE_ENTER

struct PyroFieldWrangleGpuForm {
    // What the GPU compiler made of the plan's source.
    struct Outcome {
        bool compiles = false;
        // Set when the compiler refused the source itself, which it refuses again every time.
        bool rejected = false;
        std::string why;
    };

    KernelGpuPlan plan;
    // Under lock: the compile of plan.source, once started, and how many were started.
    std::mutex lock;
    std::shared_future<Outcome> compiled;
    std::uint64_t attempt = 0;
};

namespace {

#ifdef NATRON_HAVE_GPU

using GpuOutcome = PyroFieldWrangleGpuForm::Outcome;

// How long a GPU context going away waits for the compiles still running on its runtime.
const std::chrono::seconds kCompileTeardownWait(2);

// The compile threads still running, by runtime. Never destroyed, as a detached thread may end
// during static destruction.
struct CompileThreads {
    std::mutex mutex;
    std::condition_variable ended;
    std::map<const gpu::GpuRuntime*, int> running;
};

CompileThreads&
compileThreads()
{
    static CompileThreads* threads = new CompileThreads;

    return *threads;
}

bool
waitForCompiles(const gpu::GpuRuntime& runtime)
{
    CompileThreads& threads = compileThreads();
    std::unique_lock<std::mutex> lock(threads.mutex);

    return threads.ended.wait_for(lock, kCompileTeardownWait, [&]() { return threads.running[&runtime] == 0; });
}

// Keeps the runtime hold itself, as nothing waits for it to end but the runtime's teardown, and
// lets go of it before it counts itself out.
void
runCompile(gpu::GpuRuntime* runtime,
           std::shared_ptr<void> hold,
           std::string source,
           std::shared_ptr<std::promise<GpuOutcome>> promise)
{
    GpuOutcome outcome;
    try {
        outcome.compiles = geoKernelGpuCompiles(source, *runtime, &outcome.why, &outcome.rejected);
    } catch (const std::exception& e) {
        outcome.why = std::string("the GPU compiler failed: ") + e.what();
    } catch (...) {
        outcome.why = "the GPU compiler failed";
    }
    promise->set_value(std::move(outcome));
    promise.reset();
    hold.reset();

    CompileThreads& threads = compileThreads();
    {
        std::lock_guard<std::mutex> lock(threads.mutex);
        --threads.running[runtime];
    }
    threads.ended.notify_all();
}

// Fulfils promise with the GPU compile of source on a thread of its own, which primes the
// runtime's pipeline cache for the solve.
void
startCompile(const std::string& source,
             std::promise<GpuOutcome> promise)
{
    GpuOutcome failed;
    GpuContext* const gpuContext = appPTR ? appPTR->getGpuContext() : nullptr;
    std::shared_ptr<void> hold = (gpuContext && gpuContext->isAvailable()) ? gpuContext->holdRuntime() : std::shared_ptr<void>();
    gpu::GpuRuntime* const runtime = hold ? gpuContext->runtime() : nullptr;
    if (!runtime) {
        failed.why = "the GPU is unavailable";
        promise.set_value(std::move(failed));

        return;
    }
    static std::once_flag registered;
    std::call_once(registered, []() { GpuContext::addTeardownWaiter(waitForCompiles); });

    CompileThreads& threads = compileThreads();
    {
        std::lock_guard<std::mutex> lock(threads.mutex);
        ++threads.running[runtime];
    }
    const std::shared_ptr<std::promise<GpuOutcome>> shared = std::make_shared<std::promise<GpuOutcome>>(std::move(promise));
    try {
        std::thread(runCompile, runtime, std::move(hold), source, shared).detach();
    } catch (const std::exception& e) {
        {
            std::lock_guard<std::mutex> lock(threads.mutex);
            --threads.running[runtime];
        }
        threads.ended.notify_all();
        failed.why = std::string("the GPU compile could not start: ") + e.what();
        shared->set_value(std::move(failed));
    }
}

// Whether form's kernel is compiled, starting its compile when none is under way; a solve does
// not wait for it, so the frames before it is ready solve on the CPU.
bool
gpuFormReady(PyroFieldWrangleGpuForm& form,
             std::string* why)
{
    std::promise<GpuOutcome> promise;
    std::shared_future<GpuOutcome> compiled;
    std::uint64_t attempt = 0;
    bool starts = false;
    {
        std::lock_guard<std::mutex> lock(form.lock);
        if (!form.compiled.valid()) {
            form.compiled = promise.get_future().share();
            ++form.attempt;
            starts = true;
        }
        compiled = form.compiled;
        attempt = form.attempt;
    }
    if (starts) {
        startCompile(form.plan.source, std::move(promise));
    }
    if (compiled.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        if (why) {
            *why = "its GPU kernel is still compiling";
        }

        return false;
    }
    const GpuOutcome& outcome = compiled.get();
    if (outcome.compiles) {
        return true;
    }
    if (!outcome.rejected) {
        // A device failure may pass: a later frame compiles again.
        std::lock_guard<std::mutex> lock(form.lock);
        if (form.attempt == attempt) {
            form.compiled = std::shared_future<GpuOutcome>();
        }
    }
    if (why) {
        *why = outcome.why;
    }

    return false;
}

#endif // NATRON_HAVE_GPU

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
                         std::shared_ptr<PyroFieldWrangleGpuForm> gpu,
                         GeoKernelParameters parameters,
                         PyroSideInputTilesConstPtr side,
                         double frame,
                         double time,
                         std::string name)
        : _program(std::move(program))
        , _gpu(std::move(gpu))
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
#ifdef NATRON_HAVE_GPU
        if (!_gpu->plan.runsOnGpu()) {
            if (why) {
                *why = _gpu->plan.cpuOnlyReason;
            }

            return false;
        }

        return gpuFormReady(*_gpu, why);
#else
        if (why) {
            *why = "built without the GPU backend";
        }

        return false;
#endif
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

#ifdef NATRON_HAVE_GPU
    virtual gpu::GpuStatus recordGpu(PyroMicrosolverGpu& recorder,
                                     const SparseTileField& field,
                                     SparseTileFieldGpu& device,
                                     const PyroSubstep& sub) const OVERRIDE FINAL
    {
        PyroFieldKernelRunOptions options;
        options.frame = _frame;
        options.time = _time;
        options.timeInc = sub.dt;
        options.parameters = &_parameters;
        gpu::GpuStatus status = pyroFieldKernelRecordGpu(recorder, *_program, _gpu->plan, field, device, options);
        if (!status && !status.aborted) {
            status.message = _name + ": " + status.message;
        }

        return status;
    }
#endif

private:
    std::shared_ptr<const KernelProgram> _program;
    std::shared_ptr<PyroFieldWrangleGpuForm> _gpu;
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
            compiled->gpu = std::make_shared<PyroFieldWrangleGpuForm>();
            compiled->gpu->plan = kernelGpuPlan(*program, pyroFieldKernelGpuTarget());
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

    return std::make_shared<PyroFieldWrangleStep>(compiled->program, compiled->gpu, std::move(parameters), std::move(side), substepTime,
                                                  substepTime * inputs.secondsPerFrame, getScriptName_mt_safe());
}

NATRON_NAMESPACE_EXIT
