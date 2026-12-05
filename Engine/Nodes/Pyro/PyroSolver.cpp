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

#include "PyroSolver.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <QtCore/QCoreApplication>
#include <QtCore/QString>
#include <QtCore/QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/GpuWeight.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Loop/LoopBegin.h"
#include "Engine/Project.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

#ifdef NATRON_HAVE_GPU
constexpr std::chrono::milliseconds kGpuInitPoll(20);
constexpr std::chrono::milliseconds kGpuInitWait(10000);
#endif

std::string
spillParent()
{
    return (appPTR->getDiskCacheLocation() + QString::fromUtf8("/PyroSolver")).toStdString();
}

std::vector<std::string>
splitNames(const std::string& text)
{
    std::vector<std::string> names;
    std::istringstream in(text);
    std::string name;
    while (in >> name) {
        names.push_back(name);
    }

    return names;
}

std::size_t
boxVoxels(const SparseTileResizeSettings& bounds,
          double voxelSize)
{
    double voxels = 1.;
    for (int a = 0; a < 3; ++a) {
        voxels *= std::ceil(bounds.size[static_cast<std::size_t>(a)] / voxelSize);
    }

    return std::isfinite(voxels) ? static_cast<std::size_t>(std::max(0., voxels)) : 0;
}

template <typename KnobT>
void
setKnobEnabled(const std::weak_ptr<KnobT>& knob,
               bool enabled)
{
    if (const std::shared_ptr<KnobT> locked = knob.lock()) {
        locked->setAllDimensionsEnabled(enabled);
    }
}

} // anonymous namespace

struct PyroSolver::Resident {
    GeoSimSeries series;
    int frame = 0;
    std::unique_ptr<PyroStepper> stepper;
    // Keeps the GPU runtime the stepper's device buffers belong to from being recreated.
    std::shared_ptr<void> gpuHold;
    GeoDetailConstPtr output;
};

struct PyroSolver::GpuChoice {
    gpu::GpuRuntime* runtime = nullptr;
    std::shared_ptr<void> hold;
    std::string unavailable;
};

/**
 * @brief Shows a walk's progress in the progress panel, cancellable, while no other walk of the
 * node shows its own. Off the main thread updates are sent at most once per kReportInterval.
 **/
class PyroSolveProgress {
public:
    explicit PyroSolveProgress(EffectInstance* effect)
        : _app(effect->getApp())
        , _node(effect->getNode())
        , _mainThread(!qApp || (QThread::currentThread() == qApp->thread()))
    {
    }

    ~PyroSolveProgress()
    {
        const AppInstancePtr app = _app.lock();
        const NodePtr node = _node.lock();
        if (_held && app && node) {
            app->progressEnd(node);
        }
    }

    PyroSolveProgress(const PyroSolveProgress&) = delete;
    PyroSolveProgress& operator=(const PyroSolveProgress&) = delete;

    void start(const std::string& message)
    {
        const AppInstancePtr app = _app.lock();
        const NodePtr node = _node.lock();
        if (!app || !node) {
            return;
        }
        _held = true;
        // From another thread the task is registered later, when the main thread gets to it: until
        // then an update finds none, which is no cancel.
        _registered = _mainThread;
        app->progressStart(node, message, std::string(), true);
    }

    // False once the user cancelled.
    bool update(double progress)
    {
        const Clock::time_point now = Clock::now();
        if (!_held || (!_mainThread && ((now - _lastReport) < kReportInterval))) {
            return true;
        }
        _lastReport = now;
        const AppInstancePtr app = _app.lock();
        const NodePtr node = _node.lock();
        if (!app || !node) {
            return true;
        }
        if (app->progressUpdate(node, progress)) {
            _registered = true;

            return true;
        }

        return !_registered;
    }

private:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::milliseconds kReportInterval { 100 };

    AppInstanceWPtr _app;
    NodeWPtr _node;
    const bool _mainThread;
    bool _held = false;
    bool _registered = false;
    Clock::time_point _lastReport = Clock::now();
};

PyroSolver::PyroSolver(NodePtr node)
    : NativeEffectBase(node)
    , _simCache(new GeoSimCache((std::size_t)kPyroSolverDefaultCacheMemoryMB << 20))
{
}

PyroSolver::~PyroSolver()
{
}

const NodeSpec*
PyroSolver::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PyroSolver::initializeKnobs()
{
    KnobPagePtr setup = createKnob<KnobPage>(tr("Setup").toStdString());

    KnobButtonPtr resetSimulation = createKnob<KnobButton>(tr("Reset Simulation").toStdString());
    resetSimulation->setName(kPyroSolverParamResetSimulation);
    resetSimulation->setHashExempt(true);
    resetSimulation->setHintToolTip(tr("Forgets every solved frame, so the simulation solves again from Start Frame.").toStdString());
    setup->addKnob(resetSimulation);
    _resetSimulation = resetSimulation;

    KnobIntPtr startFrame = createKnob<KnobInt>(tr("Start Frame").toStdString());
    startFrame->setName(kPyroSolverParamStartFrame);
    startFrame->setAnimationEnabled(false);
    startFrame->setHintToolTip(tr("The first frame solved, from an empty field. Before it the output is empty.").toStdString());
    startFrame->setDefaultValue(1);
    setup->addKnob(startFrame);
    _startFrame = startFrame;

    std::vector<ChoiceOption> setups;
    setups.push_back(ChoiceOption("none", tr("None").toStdString(), tr("Leaves every parameter as it is.").toStdString()));
    KnobChoicePtr quickSetups = geoAddChoiceKnob(this, setup, tr("Quick Setups").toStdString(), kPyroSolverParamQuickSetups,
                                                 tr("Sets the parameters for a common kind of simulation.").toStdString(), setups, 0);
    quickSetups->setHashExempt(true);
    quickSetups->setIsPersistent(false);
    _quickSetups = quickSetups;

    initializeSetupKnobs(setup);

    KnobPagePtr bounds = createKnob<KnobPage>(tr("Bounds").toStdString());
    initializeBoundsKnobs(bounds);
} // PyroSolver::initializeKnobs

void
PyroSolver::initializeSetupKnobs(const KnobPagePtr& page)
{
    KnobDoublePtr voxelSize = geoAddDoubleKnob(this, page, tr("Voxel Size").toStdString(), kPyroSolverParamVoxelSize,
                                               tr("The edge of a voxel of the scalar fields, in world units. Halving it "
                                                  "multiplies the voxels, and the cost, by eight.")
                                                   .toStdString(),
                                               0.1, 1e-6, 1.);
    voxelSize->setAnimationEnabled(false);
    _voxelSize = voxelSize;

    KnobDoublePtr velocityVoxelScale = geoAddDoubleKnob(this, page, tr("Velocity Voxel Scale").toStdString(), kPyroSolverParamVelocityVoxelScale,
                                                        tr("The velocity's voxel size as a multiple of Voxel Size. Above 1 the "
                                                           "velocity and its pressure solve are coarser and cheaper.")
                                                            .toStdString(),
                                                        1., 1e-3, 4.);
    velocityVoxelScale->setAnimationEnabled(false);
    _velocityVoxelScale = velocityVoxelScale;

    _timeScale = geoAddDoubleKnob(this, page, tr("Time Scale").toStdString(), kPyroSolverParamTimeScale,
                                  tr("The simulated time a frame lasts, as a multiple of the project's frame duration: "
                                     "below 1 the smoke moves in slow motion.")
                                      .toStdString(),
                                  1., 0., 4.);

    std::vector<ChoiceOption> types;
    types.push_back(ChoiceOption("sparse", tr("Sparse").toStdString(),
                                 tr("Only the tiles near the smoke are simulated, and they follow it (Bounds).").toStdString()));
    types.push_back(ChoiceOption("dense", tr("Dense").toStdString(),
                                 tr("Every tile of the Size and Center box is simulated, whatever it holds.").toStdString()));
    types.push_back(ChoiceOption("minimalGpu", tr("Minimal GPU").toStdString(),
                                 tr("The box of Dense stays on the GPU from frame to frame with fixed substeps: the fastest "
                                    "playback, but nothing is cached, so going back solves again from Start Frame.")
                                     .toStdString()));
    KnobChoicePtr simulationType = geoAddChoiceKnob(this, page, tr("Simulation Type").toStdString(), kPyroSolverParamSimulationType,
                                                    tr("How much of space is simulated and where the field lives between frames.").toStdString(),
                                                    types, ePyroSimulationSparse);
    _simulationType = simulationType;

    std::vector<ChoiceOption> gpuModes;
    gpuModes.push_back(ChoiceOption("auto", tr("Auto").toStdString(),
                                    tr("The GPU solves a frame when one is available and the field is large enough to gain from it.").toStdString()));
    gpuModes.push_back(ChoiceOption("on", tr("On").toStdString(),
                                    tr("The GPU solves every frame. Without a usable GPU the CPU does, with a warning.").toStdString()));
    gpuModes.push_back(ChoiceOption("off", tr("Off").toStdString(), tr("The CPU solves every frame.").toStdString()));
    _useGpu = geoAddChoiceKnob(this, page, tr("Use GPU").toStdString(), kPyroSolverParamUseGpu,
                               tr("Where the simulation is solved. Minimal GPU always uses the GPU when there is one.").toStdString(),
                               gpuModes, ePyroUseGpuAuto);

    KnobIntPtr globalSubsteps = geoAddKnob<KnobInt>(this, page, tr("Global Substeps").toStdString(), kPyroSolverParamGlobalSubsteps,
                                                    tr("Equal parts each frame is solved in, every one sourcing again; the CFL "
                                                       "substeps split each part further.")
                                                        .toStdString());
    globalSubsteps->setMinimum(1);
    globalSubsteps->setDisplayMinimum(1);
    globalSubsteps->setDisplayMaximum(10);
    globalSubsteps->setDefaultValue(1);
    _globalSubsteps = globalSubsteps;

    KnobIntPtr maxSubsteps = geoAddKnob<KnobInt>(this, page, tr("Max Substeps").toStdString(), kPyroSolverParamMaxSubsteps,
                                                 tr("The most substeps a global substep is split into to keep within CFL Condition. "
                                                    "Minimal GPU always takes this many.")
                                                     .toStdString());
    maxSubsteps->setMinimum(1);
    maxSubsteps->setDisplayMinimum(1);
    maxSubsteps->setDisplayMaximum(10);
    maxSubsteps->setDefaultValue(1);
    _maxSubsteps = maxSubsteps;

    _cflCondition = geoAddDoubleKnob(this, page, tr("CFL Condition").toStdString(), kPyroSolverParamCflCondition,
                                     tr("The most voxels the fastest smoke may move in a substep before the step is split, up to "
                                        "Max Substeps. Not used by Minimal GPU, whose substeps are fixed.")
                                         .toStdString(),
                                     1., 1e-3, 10.);

    std::vector<ChoiceOption> reflections;
    reflections.push_back(ChoiceOption("disabled", tr("Disabled").toStdString(), tr("One projection per substep.").toStdString()));
    reflections.push_back(ChoiceOption("singleProject", tr("Single Project").toStdString(),
                                       tr("Reflects the velocity about a half-step projection, which keeps more of the swirl, "
                                          "for one extra pressure solve.")
                                           .toStdString()));
    reflections.push_back(ChoiceOption("doubleProject", tr("Double Project").toStdString(),
                                       tr("As Single Project, and projects the result again so it leaves divergence-free.").toStdString()));
    _advectionReflection = geoAddChoiceKnob(this, page, tr("Advection Reflection").toStdString(), kPyroSolverParamAdvectionReflection,
                                            tr("Trades pressure solves for less energy lost to advection.").toStdString(), reflections,
                                            (int)PyroAdvectionReflection::eSingleProject);

    _reflectionAmount = geoAddDoubleKnob(this, page, tr("Reflection Amount").toStdString(), kPyroSolverParamReflectionAmount,
                                         tr("How much of the reflection is applied: 0 behaves as Disabled.").toStdString(), 1., 0., 1.);

    KnobBoolPtr cacheSimulation = geoAddBoolKnob(this, page, tr("Cache Simulation").toStdString(), kPyroSolverParamCacheSimulation,
                                                 tr("Keeps every solved frame, so playing back or scrubbing does not solve it again. "
                                                    "Off, only the last solved frame is kept. Not used by Minimal GPU, which keeps none.")
                                                     .toStdString(),
                                                 true);
    cacheSimulation->setHashExempt(true);
    _cacheSimulation = cacheSimulation;

    KnobIntPtr cacheMemory = geoAddKnob<KnobInt>(this, page, tr("Cache Memory").toStdString(), kPyroSolverParamCacheMemory,
                                                 tr("The RAM the solved frames of this node may hold, in MB. Past it the least "
                                                    "recently used go to the disk cache directory. Not used by Minimal GPU.")
                                                     .toStdString());
    cacheMemory->setHashExempt(true);
    cacheMemory->setMinimum(0);
    cacheMemory->setDisplayMinimum(0);
    cacheMemory->setDisplayMaximum(65536);
    cacheMemory->setDefaultValue(kPyroSolverDefaultCacheMemoryMB);
    _cacheMemory = cacheMemory;
} // PyroSolver::initializeSetupKnobs

void
PyroSolver::initializeBoundsKnobs(const KnobPagePtr& page)
{
    const std::string sparseOnly = tr(" Only Sparse uses it: Dense and Minimal GPU keep every tile of the box.").toStdString();

    _limitMaximumSize = geoAddBoolKnob(this, page, tr("Limit Maximum Size").toStdString(), kPyroSolverParamLimitMaximumSize,
                                       tr("Clips the simulated region to the Size and Center box. Dense and Minimal GPU always do.").toStdString(),
                                       false);

    KnobDoublePtr size = AppManager::createKnob<KnobDouble>(this, tr("Size").toStdString(), 3);
    size->setName(kPyroSolverParamSize);
    size->setHintToolTip(tr("The box's extent along x, y and z, in world units.").toStdString());
    size->setAnimationEnabled(false);
    size->setMinimum(0.);
    for (int d = 0; d < 3; ++d) {
        size->setDisplayMaximum(20., d);
    }
    size->setDefaultValue(4., 0);
    size->setDefaultValue(6., 1);
    size->setDefaultValue(4., 2);
    page->addKnob(size);
    _size = size;

    KnobDoublePtr center = AppManager::createKnob<KnobDouble>(this, tr("Center").toStdString(), 3);
    center->setName(kPyroSolverParamCenter);
    center->setHintToolTip(tr("The box's centre, in world units.").toStdString());
    center->setAnimationEnabled(false);
    center->setDefaultValue(0., 0);
    center->setDefaultValue(2., 1);
    center->setDefaultValue(0., 2);
    page->addKnob(center);
    _center = center;

    _padding = geoAddDoubleKnob(this, page, tr("Padding").toStdString(), kPyroSolverParamPadding,
                                tr("Room kept around the voxels of the reference fields, in world units, when Expand By "
                                   "Velocity is off.")
                                        .toStdString()
                                    + sparseOnly,
                                0.2, 0., 2.);
    _referenceFields = geoAddStringKnob(this, page, tr("Reference Fields").toStdString(), kPyroSolverParamReferenceFields,
                                        tr("The fields, separated by spaces, whose voxels above Reference Threshold keep their "
                                           "surroundings simulated.")
                                                .toStdString()
                                            + sparseOnly,
                                        kPyroDensityField);
    _referenceThreshold = geoAddDoubleKnob(this, page, tr("Reference Threshold").toStdString(), kPyroSolverParamReferenceThreshold,
                                           tr("The value a reference field's voxel must exceed to count.").toStdString() + sparseOnly,
                                           0.001, 0., 0.1);
    _extraFields = geoAddStringKnob(this, page, tr("Extra Fields").toStdString(), kPyroSolverParamExtraFields,
                                    tr("Fields, separated by spaces, whose tiles holding anything stay simulated, without padding.").toStdString() + sparseOnly,
                                    std::string());
    _resizeInFullTiles = geoAddBoolKnob(this, page, tr("Resize In Full Tiles").toStdString(), kPyroSolverParamResizeInFullTiles,
                                        tr("Pads around whole tiles rather than around the voxels above the threshold: cheaper "
                                           "to work out, and a little larger.")
                                                .toStdString()
                                            + sparseOnly,
                                        false);
    _extrapolateVelocityIntoNewTiles = geoAddBoolKnob(this, page, tr("Extrapolate Velocity Into New Tiles").toStdString(),
                                                      kPyroSolverParamExtrapolateVelocityIntoNewTiles,
                                                      tr("Fills tiles the region grows into with the velocity next to them, "
                                                         "fading by Falloff, instead of still air.")
                                                              .toStdString()
                                                          + sparseOnly,
                                                      false);
    _falloff = geoAddDoubleKnob(this, page, tr("Falloff").toStdString(), kPyroSolverParamFalloff,
                                tr("How fast the extrapolated velocity fades with distance, per world unit.").toStdString() + sparseOnly,
                                0., 0., 10.);
    _blendWidth = geoAddDoubleKnob(this, page, tr("Blend Width").toStdString(), kPyroSolverParamBlendWidth,
                                   tr("The band the extrapolated velocity fades out over, as a multiple of the padding.").toStdString() + sparseOnly,
                                   0., 0., 4.);
    _expandByVelocity = geoAddBoolKnob(this, page, tr("Expand By Velocity").toStdString(), kPyroSolverParamExpandByVelocity,
                                       tr("Replaces Padding with Min Padding grown ahead of the smoke by Expansion Rate and "
                                          "sideways by Tangential Rate times its speed.")
                                               .toStdString()
                                           + sparseOnly,
                                       false);
    _minPadding = geoAddDoubleKnob(this, page, tr("Min Padding").toStdString(), kPyroSolverParamMinPadding,
                                   tr("The padding of still smoke, and behind moving smoke, in world units.").toStdString() + sparseOnly,
                                   0.1, 0., 2.);
    _maxPadding = geoAddDoubleKnob(this, page, tr("Max Padding").toStdString(), kPyroSolverParamMaxPadding,
                                   tr("The most padding fast smoke gets, in world units.").toStdString() + sparseOnly, 1., 0., 10.);
    _expansionRate = geoAddDoubleKnob(this, page, tr("Expansion Rate").toStdString(), kPyroSolverParamExpansionRate,
                                      tr("Padding ahead of the smoke per unit of speed, in seconds.").toStdString() + sparseOnly,
                                      1., 0., 4.);
    _tangentialRate = geoAddDoubleKnob(this, page, tr("Tangential Rate").toStdString(), kPyroSolverParamTangentialRate,
                                       tr("Padding across the smoke's motion per unit of speed, in seconds.").toStdString() + sparseOnly,
                                       0.25, 0., 4.);
} // PyroSolver::initializeBoundsKnobs

void
PyroSolver::refreshEnabledKnobs()
{
    const KnobChoicePtr type = _simulationType.lock();
    const int simulationType = type ? type->getValue() : ePyroSimulationSparse;
    const bool sparse = simulationType == ePyroSimulationSparse;
    const bool minimal = simulationType == ePyroSimulationMinimalGpu;

    setKnobEnabled(_useGpu, !minimal);
    setKnobEnabled(_cflCondition, !minimal);
    setKnobEnabled(_cacheSimulation, !minimal);
    setKnobEnabled(_cacheMemory, !minimal);

    setKnobEnabled(_limitMaximumSize, sparse);
    setKnobEnabled(_padding, sparse);
    setKnobEnabled(_referenceFields, sparse);
    setKnobEnabled(_referenceThreshold, sparse);
    setKnobEnabled(_extraFields, sparse);
    setKnobEnabled(_resizeInFullTiles, sparse);
    setKnobEnabled(_extrapolateVelocityIntoNewTiles, sparse);
    setKnobEnabled(_falloff, sparse);
    setKnobEnabled(_blendWidth, sparse);
    setKnobEnabled(_expandByVelocity, sparse);
    setKnobEnabled(_minPadding, sparse);
    setKnobEnabled(_maxPadding, sparse);
    setKnobEnabled(_expansionRate, sparse);
    setKnobEnabled(_tangentialRate, sparse);
}

void
PyroSolver::onKnobsLoaded()
{
    refreshEnabledKnobs();
}

bool
PyroSolver::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    const KnobButtonPtr reset = _resetSimulation.lock();
    if (reset && (k == reset.get())) {
        resetSimulation();

        return true;
    }
    const KnobChoicePtr type = _simulationType.lock();
    if (type && (k == type.get())) {
        refreshEnabledKnobs();

        return true;
    }
    const KnobIPtr cache[] = { _cacheSimulation.lock(), _cacheMemory.lock() };
    for (const KnobIPtr& knob : cache) {
        if (knob && (k == knob.get())) {
            _simCache->setBudget(readSettings().cacheBytes);

            return true;
        }
    }

    return false;
}

PyroSolver::Settings
PyroSolver::readSettings() const
{
    Settings s;
    if (const KnobIntPtr k = _startFrame.lock()) {
        s.startFrame = k->getValue();
    }
    if (const KnobChoicePtr k = _simulationType.lock()) {
        s.simulationType = (PyroSimulationTypeEnum)std::clamp(k->getValue(), 0, (int)ePyroSimulationMinimalGpu);
    }
    if (const KnobChoicePtr k = _useGpu.lock()) {
        s.useGpu = (PyroUseGpuEnum)std::clamp(k->getValue(), 0, (int)ePyroUseGpuOff);
    }
    if (const KnobDoublePtr k = _voxelSize.lock()) {
        s.voxelSize = k->getValue();
    }
    if (const KnobDoublePtr k = _velocityVoxelScale.lock()) {
        s.velocityVoxelScale = k->getValue();
    }
    if (const KnobBoolPtr k = _cacheSimulation.lock()) {
        s.cacheSimulation = k->getValue();
    }
    if (const KnobIntPtr k = _cacheMemory.lock()) {
        s.cacheBytes = (std::size_t)std::max(0, k->getValue()) << 20;
    }

    return s;
}

PyroStepSettings
PyroSolver::readStepSettings(double time) const
{
    const ViewSpec view = ViewSpec::current();
    PyroStepSettings p;
    const AppInstancePtr app = getApp();
    p.framesPerSecond = app ? app->getProjectFrameRate() : 24.;
    p.timeScale = geoKnobValueAt<double>(_timeScale, p.timeScale, time, view);
    p.globalSubsteps = geoKnobValueAt<int>(_globalSubsteps, p.globalSubsteps, time, view);
    p.maxSubsteps = geoKnobValueAt<int>(_maxSubsteps, p.maxSubsteps, time, view);
    p.cflCondition = geoKnobValueAt<double>(_cflCondition, p.cflCondition, time, view);
    const int reflection = geoKnobValueAt<int>(_advectionReflection, (int)p.project.reflection, time, view);
    p.project.reflection = (PyroAdvectionReflection)std::clamp(reflection, 0, (int)PyroAdvectionReflection::eDoubleProject);
    p.project.reflectionAmount = geoKnobValueAt<double>(_reflectionAmount, p.project.reflectionAmount, time, view);

    SparseTileResizeSettings& b = p.bounds;
    b.limitMaximumSize = geoKnobValueAt<bool>(_limitMaximumSize, b.limitMaximumSize, time, view);
    for (int d = 0; d < 3; ++d) {
        b.size[static_cast<std::size_t>(d)] = geoKnobValueAt<double>(_size, b.size[static_cast<std::size_t>(d)], time, view, d);
        b.center[static_cast<std::size_t>(d)] = geoKnobValueAt<double>(_center, b.center[static_cast<std::size_t>(d)], time, view, d);
    }
    b.padding = geoKnobValueAt<double>(_padding, b.padding, time, view);
    b.referenceFields = splitNames(geoKnobValueAt<std::string>(_referenceFields, std::string(), time, view));
    b.referenceThreshold = (float)geoKnobValueAt<double>(_referenceThreshold, b.referenceThreshold, time, view);
    b.extraFields = splitNames(geoKnobValueAt<std::string>(_extraFields, std::string(), time, view));
    b.resizeInFullTiles = geoKnobValueAt<bool>(_resizeInFullTiles, b.resizeInFullTiles, time, view);
    b.extrapolateVelocityIntoNewTiles = geoKnobValueAt<bool>(_extrapolateVelocityIntoNewTiles, b.extrapolateVelocityIntoNewTiles, time, view);
    b.falloff = geoKnobValueAt<double>(_falloff, b.falloff, time, view);
    b.blendwidth = geoKnobValueAt<double>(_blendWidth, b.blendwidth, time, view);
    b.expandByVelocity = geoKnobValueAt<bool>(_expandByVelocity, b.expandByVelocity, time, view);
    b.minPadding = geoKnobValueAt<double>(_minPadding, b.minPadding, time, view);
    b.maxPadding = geoKnobValueAt<double>(_maxPadding, b.maxPadding, time, view);
    b.expansionRate = geoKnobValueAt<double>(_expansionRate, b.expansionRate, time, view);
    b.tangentialRate = geoKnobValueAt<double>(_tangentialRate, b.tangentialRate, time, view);

    const KnobChoicePtr type = _simulationType.lock();
    const int simulationType = type ? type->getValue() : ePyroSimulationSparse;
    if (simulationType != ePyroSimulationSparse) {
        b.limitMaximumSize = true;
        b.dense = true;
        b.extrapolateVelocityIntoNewTiles = false;
    }
    if (simulationType == ePyroSimulationMinimalGpu) {
        p.staticBounds = true;
        p.fixedSubsteps = true;
    }

    return p;
} // PyroSolver::readStepSettings

void
PyroSolver::resetSimulation()
{
    _simCache->clear();
    {
        std::lock_guard<std::mutex> lock(_residentMutex);
        _resident.reset();
    }
    // The output at every frame changes, though no knob that is hashed did.
    ++_resetGeneration;
    const NodePtr node = getNode();
    if (!node || !node->isActivated()) {
        return;
    }
    node->markHashDirty();
    const AppInstancePtr app = getApp();
    if (app && qApp && (QThread::currentThread() == qApp->thread())) {
        app->renderAllViewers(true);
    }
}

std::uint64_t
PyroSolver::getSolvedFrameCount() const
{
    return _solvedFrames.load();
}

std::uint64_t
PyroSolver::getGpuSolvedFrameCount() const
{
    return _gpuSolvedFrames.load();
}

const GeoSimCache&
PyroSolver::getSimCache() const
{
    return *_simCache;
}

bool
PyroSolver::needsOrderedFrames() const
{
    return true;
}

StatusEnum
PyroSolver::getPreferredMetadataAt(double /*time*/,
                                   ViewIdx /*view*/,
                                   NodeMetadata& metadata)
{
    // The result of the frame before changes with the frame, even under a time-invariant input.
    metadata.setIsFrameVarying(true);

    return eStatusOK;
}

bool
PyroSolver::pullsInputInRender(int inputNb,
                               double /*time*/,
                               ViewIdx /*view*/,
                               const RenderContextPtr& /*context*/) const
{
    return inputNb == 0;
}

void
PyroSolver::appendNodeContentHash(ContentHasher& h) const
{
    h.appendI64((std::int64_t)_resetGeneration.load());
    // Every step's length follows the project's frame rate, which is no knob of this node.
    const AppInstancePtr app = getApp();
    h.appendDouble(app ? app->getProjectFrameRate() : 24.);
}

void
PyroSolver::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);

    _cooks.onHashChanged(hash);
    _simCache->retainHash(hash);
    std::lock_guard<std::mutex> lock(_residentMutex);
    if (_resident && (_resident->series.hash != hash)) {
        _resident.reset();
    }
}

void
PyroSolver::abortCooksStaleAfterEdit()
{
    _cooks.abortStaleAfterEdit();
}

void
PyroSolver::postMessage(MessageTypeEnum type,
                        const std::string& message)
{
    std::lock_guard<std::mutex> lock(_messageMutex);

    refreshLoopMessage(getNode(), type, message, &_posted);
}

StatusEnum
PyroSolver::fail(const std::string& message,
                 std::string* errorMessage)
{
    const std::string full = getScriptName_mt_safe() + ": " + message;

    postMessage(eMessageTypeError, full);
    if (errorMessage) {
        *errorMessage = full;
    }

    return eStatusFailed;
}

StatusEnum
PyroSolver::readSources(const GeoRenderActionArgs& args,
                        int frame,
                        const SparseTileField& like,
                        SparseTileField* sources,
                        std::string* errorMessage)
{
    *sources = pyroSourceField(like);
    const EffectInstancePtr input = getInput(0);
    if (!input || !input->producesGeometryData()) {
        return eStatusOK;
    }
    GeoDetailConstPtr detail;
    std::string inputError;
    const RenderRoIRetCode code = input->evaluateGeometry(EvaluateGeometryArgs((double)frame, args.view, args.byPassCache, getCurrentRenderContext()),
                                                          &detail, &inputError);
    if (code != eRenderRoIRetCodeOk) {
        if ((code == eRenderRoIRetCodeAborted) || aborted()) {
            return eStatusFailed;
        }

        return fail(tr("Volumes For Sourcing failed at frame %1: %2").arg(frame).arg(QString::fromUtf8(inputError.c_str())).toStdString(),
                    errorMessage);
    }
    if (!detail) {
        return eStatusOK;
    }
    std::string importError;
    bool ok = true;
    detail->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!ok || (detail->primitiveType(prim) != eGeoPrimitiveVDB)) {
            return;
        }
        const int field = sources->scalarFieldIndex(std::string(geoVDBName(*detail, prim)));
        if (field >= 0) {
            ok = sparseTileImportScalar(*sources, field, geoVDBGrid(*detail, prim), &importError);
        }
    });
    if (!ok) {
        return fail(tr("a source volume at frame %1 could not be read: %2").arg(frame).arg(QString::fromUtf8(importError.c_str())).toStdString(),
                    errorMessage);
    }

    return eStatusOK;
} // PyroSolver::readSources

PyroSolver::GpuChoice
PyroSolver::chooseGpu(const Settings& s,
                      std::size_t activeVoxels)
{
    GpuChoice choice;
    const bool required = (s.simulationType == ePyroSimulationMinimalGpu) || (s.useGpu == ePyroUseGpuOn);
    const bool wanted = required || ((s.useGpu == ePyroUseGpuAuto) && ((double)activeVoxels >= kGpuRegionMinPixels));
    if (!wanted) {
        return choice;
    }
#ifdef NATRON_HAVE_GPU
    GpuContext* context = appPTR ? appPTR->getGpuContext() : nullptr;
    if (!context) {
        choice.unavailable = "GPU compute is turned off in the preferences";
    } else {
        for (std::chrono::milliseconds waited(0); context->isInitializing() && (waited < kGpuInitWait); waited += kGpuInitPoll) {
            if (aborted()) {
                break;
            }
            (void)context->waitForInit(kGpuInitPoll);
        }
        if (!context->recoverIfLost() || !context->isAvailable()) {
            const std::string reason = context->unavailableReason();
            choice.unavailable = !reason.empty() ? reason : std::string("no usable Vulkan device is available");
        } else {
            choice.hold = context->holdRuntime();
            choice.runtime = context->runtime();
            if (!choice.hold || !choice.runtime || choice.runtime->isLost()) {
                choice = GpuChoice();
                choice.unavailable = "the Vulkan device was lost";
            }
        }
    }
#else
    choice.unavailable = "Natron was built without the Vulkan backend";
#endif
    if (!choice.runtime && !required) {
        choice.unavailable.clear();
    }

    return choice;
} // PyroSolver::chooseGpu

std::unique_ptr<PyroSolver::Resident>
PyroSolver::takeResident(const GeoSimSeries& series,
                         int lastFrame)
{
    std::lock_guard<std::mutex> lock(_residentMutex);
    if (!_resident || !(_resident->series == series) || (_resident->frame > lastFrame)) {
        return std::unique_ptr<Resident>();
    }

    return std::move(_resident);
}

void
PyroSolver::keepResident(std::unique_ptr<Resident> resident)
{
    std::lock_guard<std::mutex> lock(_residentMutex);
    _resident = std::move(resident);
}

std::shared_ptr<std::timed_mutex>
PyroSolver::walkMutex(const GeoSimSeries& series)
{
    std::lock_guard<std::mutex> lock(_walksMutex);

    for (auto it = _walks.begin(); it != _walks.end();) {
        // Nobody walks a series whose mutex only this map holds.
        it = ((it->second.use_count() == 1) && !(it->first == series)) ? _walks.erase(it) : std::next(it);
    }
    std::shared_ptr<std::timed_mutex>& walk = _walks[series];
    if (!walk) {
        walk = std::make_shared<std::timed_mutex>();
    }

    return walk;
}

StatusEnum
PyroSolver::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    const LoopEndCooks::Scope running(&_cooks);
    const Settings s = readSettings();
    const bool caching = s.simulationType != ePyroSimulationMinimalGpu;

    // A time between frames shows the frame before it: the simulation only has whole frames.
    const int frame = (int)std::floor(args.time);
    if (frame < s.startFrame) {
        *outputDetail = std::make_shared<const GeoDetail>();
        postMessage(eMessageTypeInfo, std::string());

        return eStatusOK;
    }

    _simCache->setBudget(s.cacheBytes);
    _simCache->setSpillParent(spillParent());

    GeoSimSeries series;
    series.hash = getContextFreeRenderHash();
    series.contextKey = getCurrentRenderContextKey();
    series.view = (int)args.view;
    // An edit anywhere above makes a new series; what the old one solved is of no further use. A
    // render started before the edit would forget the new one's instead.
    const NodePtr node = getNode();
    U64 current = 0;
    if (node && node->getHashValueIfUpToDate(&current) && (current == series.hash)) {
        _simCache->retainHash(series.hash);
    }
    if (!caching) {
        _simCache->clear();
    }

    const auto findKept = [&]() {
        GeoDetailConstPtr kept = caching ? _simCache->find(series, frame) : GeoDetailConstPtr();
        if (!kept) {
            std::lock_guard<std::mutex> lock(_residentMutex);
            if (_resident && (_resident->series == series) && (_resident->frame == frame)) {
                kept = _resident->output;
            }
        }

        return kept;
    };

    *outputDetail = findKept();
    if (*outputDetail) {
        postMessage(eMessageTypeInfo, std::string());

        return eStatusOK;
    }
    const std::shared_ptr<std::timed_mutex> walk = walkMutex(series);
    std::unique_lock<std::timed_mutex> walking(*walk, std::defer_lock);
    while (!walking.try_lock_for(std::chrono::milliseconds(20))) {
        if (running.editedSinceStart() || aborted() || abortIfSuperseded()) {
            return eStatusFailed;
        }
        *outputDetail = findKept();
        if (*outputDetail) {
            postMessage(eMessageTypeInfo, std::string());

            return eStatusOK;
        }
    }
    *outputDetail = findKept();
    if (*outputDetail) {
        postMessage(eMessageTypeInfo, std::string());

        return eStatusOK;
    }

    // The state to go on from: the resident field, or else the latest kept frame, or else an
    // empty field before Start Frame.
    GeoDetailConstPtr previous;
    int cachedFrom = s.startFrame - 1;
    int kept = 0;
    while (caching && !previous && _simCache->latest(series, s.startFrame, frame - 1, &kept)) {
        // Null when its spilled file cannot be read back; it is then forgotten and the next is tried.
        previous = _simCache->find(series, kept);
        cachedFrom = kept;
    }
    std::unique_ptr<Resident> state = takeResident(series, frame - 1);
    if (state && previous && (state->frame < cachedFrom)) {
        state.reset();
    }
    if (!state) {
        state.reset(new Resident);
        state->series = series;
        SparseTileField field = pyroMakeField(s.voxelSize, s.velocityVoxelScale);
        state->frame = s.startFrame - 1;
        if (previous) {
            std::string importError;
            if (!sparseTileImportFromDetail(field, *previous, &importError)) {
                return fail(tr("frame %1 could not be read back from the cache: %2").arg(cachedFrom).arg(QString::fromUtf8(importError.c_str())).toStdString(),
                            errorMessage);
            }
            state->frame = cachedFrom;
            state->output = previous;
        }
        state->stepper.reset(new PyroStepper(std::move(field)));
    }

    PyroSolveProgress progress(this);
    const int from = state->frame;
    const int total = frame - from;
    if (total > 2) {
        progress.start(tr("Solving frames %1 to %2 of %3").arg(from + 1).arg(frame).arg(QString::fromUtf8(getScriptName_mt_safe().c_str())).toStdString());
    }
    PyroStepHooks hooks;
    hooks.aborted = [&]() {
        return running.editedSinceStart() || aborted();
    };
    for (int h = from + 1; h <= frame; ++h) {
        if (running.editedSinceStart() || aborted() || abortIfSuperseded()) {
            keepResident(std::move(state));

            return eStatusFailed;
        }
        const PyroStepSettings step = readStepSettings((double)h);
        PyroStepper& stepper = *state->stepper;

        const std::size_t activeVoxels = step.bounds.dense ? boxVoxels(step.bounds, s.voxelSize)
                                                           : stepper.field().tileCount() * (std::size_t)kSparseTileVoxels;
        GpuChoice gpu = chooseGpu(s, activeVoxels);
        if (!gpu.unavailable.empty()) {
            postMessage(eMessageTypeWarning, getScriptName_mt_safe() + ": " + tr("the GPU is not available (%1): the CPU solves instead.").arg(QString::fromUtf8(gpu.unavailable.c_str())).toStdString());
        } else {
            postMessage(eMessageTypeInfo, std::string());
        }
        stepper.setGpu(gpu.runtime);
        state->gpuHold = gpu.runtime ? gpu.hold : std::shared_ptr<void>();

        SparseTileField sources(s.voxelSize, { 0., 0., 0. });
        if (readSources(args, h, stepper.field(), &sources, errorMessage) != eStatusOK) {
            return eStatusFailed;
        }
        const bool activate = !step.staticBounds;
        hooks.source = [&sources, activate](SparseTileField& field,
                                            const PyroSubstep& /*sub*/) {
            std::string sourceError;
            if (!pyroSourceMaximum(field, sources, activate, &sourceError)) {
                throw std::runtime_error(sourceError);
            }
        };

        std::string stepError;
        PyroStepStats stats;
        const PyroStepResult result = stepper.step(h, step, hooks, &stats, &stepError);
        if (result == PyroStepResult::eAborted) {
            return eStatusFailed;
        }
        if ((result != PyroStepResult::eOk) || !stepper.syncHost(&stepError)) {
            return fail(tr("frame %1 failed: %2").arg(h).arg(QString::fromUtf8(stepError.c_str())).toStdString(), errorMessage);
        }

        GeoDetailBuilder builder;
        (void)sparseTileExportToDetail(stepper.field(), builder);
        const GeoDetailConstPtr result_detail = std::make_shared<const GeoDetail>(builder.finish());

        ++_solvedFrames;
        if (stepper.usesGpu()) {
            ++_gpuSolvedFrames;
        }
        if (caching) {
            _simCache->insert(series, h, result_detail);
            if (!s.cacheSimulation) {
                _simCache->retainOnly(series, h);
            }
        }
        state->frame = h;
        state->output = result_detail;
        if (!progress.update((double)(h - from) / (double)total)) {
            keepResident(std::move(state));
            if (errorMessage) {
                *errorMessage = getScriptName_mt_safe() + ": " + tr("the solve was cancelled.").toStdString();
            }

            return eStatusFailed;
        }
    }
    *outputDetail = state->output;
    keepResident(std::move(state));

    return eStatusOK;
} // PyroSolver::renderGeometry

NATRON_NAMESPACE_EXIT
