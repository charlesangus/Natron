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
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <exception>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>

#include <QtCore/QCoreApplication>
#include <QtCore/QString>
#include <QtCore/QThread>
#include <QtCore/QThreadPool>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroSideInputCache.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/GpuWeight.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Image/CurveSnapshot.h"
#include "Engine/Nodes/Loop/LoopBegin.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverChain.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"
#include "Engine/ParallelRenderArgs.h"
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

template <typename KNOB, typename T>
T
entryValue(const NativeKnobRepeat& repeat,
           int block,
           const char* stem,
           T fallback,
           double time,
           ViewSpec view)
{
    if (const std::shared_ptr<KNOB> knob = repeat.getKnob<KNOB>(block, stem)) {
        return knob->getValueAtTime(time, 0, view);
    }

    return fallback;
}

// "densityFlameRange" -> "Density Flame Range".
std::string
labelOf(const char* name)
{
    std::string label;
    for (const char* c = name; *c; ++c) {
        if (label.empty()) {
            label += (char)std::toupper((unsigned char)*c);
        } else {
            if (std::isupper((unsigned char)*c)) {
                label += ' ';
            }
            label += *c;
        }
    }

    return label;
}

ChoiceOption
option(const char* id,
       const QString& label,
       const QString& hint = QString())
{
    return ChoiceOption(id, label.toStdString(), hint.toStdString());
}

RepeatedKnobSpec
repeatedKnob(RepeatedKnobSpec::Type type,
             const char* stem,
             const QString& label,
             const QString& hint,
             double defaultValue)
{
    RepeatedKnobSpec k;
    k.type = type;
    k.stem = stem;
    k.label = label.toStdString();
    k.hint = hint.toStdString();
    k.defaults = { defaultValue };
    k.animates = (type == RepeatedKnobSpec::Type::Double);

    return k;
}

RepeatedKnobSpec
repeatedString(const char* stem,
               const QString& label,
               const QString& hint,
               const std::string& defaultValue)
{
    RepeatedKnobSpec k = repeatedKnob(RepeatedKnobSpec::Type::String, stem, label, hint, 0.);
    k.defaultString = defaultValue;

    return k;
}

struct SourceDefaults {
    PyroSourceOperation operation;
    PyroSourceRank rank;
    const char* volume;
};

SourceDefaults
sourceDefaults(int block)
{
    switch (block) {
    case 1:
        return { PyroSourceOperation::eMaximum, PyroSourceRank::eScalar, kPyroDensityField };
    case 2:
        return { PyroSourceOperation::eMaximum, PyroSourceRank::eScalar, kPyroTemperatureField };
    case 3:
        return { PyroSourceOperation::ePull, PyroSourceRank::eVector, kSparseTileVelocityGridName };
    default:
        return { PyroSourceOperation::eMaximum, PyroSourceRank::eScalar, kPyroDensityField };
    }
}

// The settings a collider is built with; the rest only change how it is rasterized.
typedef std::tuple<int, double, std::string, std::string, bool, bool, bool, bool> ColliderKey;

ColliderKey
colliderKeyOf(const PyroCollisionSettings& s)
{
    return ColliderKey((int)s.type, s.voxelSize, s.sdfName, s.velocityName, s.usePointVelocity, s.useVolumeVelocity, s.collideWithNonSdf,
                       s.useDeformingGeometry);
}

// The input frame a collider without Use Deforming Geometry is built from: the one the first
// simulated frame collides with, or the range's first.
int
firstColliderFrame(const PyroSourceRange& range,
                   int startFrame)
{
    int first = startFrame;

    return pyroSourceFrame(range, startFrame, &first) ? first : range.first;
}

// The neighbouring input frame the collider at @p frame takes its motion from: the frame before,
// or the one after at the start of a limited range. False for a static frame or a range of one.
bool
otherColliderFrame(const PyroSourceRange& range,
                   int frame,
                   int* other)
{
    if (!range.limit) {
        *other = frame - 1;

        return true;
    }
    if (range.type == PyroSourceRangeType::eStaticFrame) {
        return false;
    }
    if (frame > range.first) {
        *other = frame - 1;

        return true;
    }
    if (frame < range.last) {
        *other = frame + 1;

        return true;
    }

    return false;
}

constexpr int kForcesInput = 2;

// Every simulation field holds a temperature; it is of use once some of it is not 0, the ambient.
bool
anyTemperature(const SparseTileField& field)
{
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    if (temperature < 0) {
        return false;
    }
    const float* data = field.scalarData(temperature);

    return std::any_of(data, data + field.tileCount() * (std::size_t)kSparseTileVoxels, [](float t) { return t != 0.f; });
}

// The scalar field @p name of a solved frame, on the active tiles of every grid the frame carries,
// as the solver holds them. Null when it cannot be read or once @p cancelled turns true.
std::unique_ptr<SparseTileField>
solvedScalarField(const GeoDetail& solved,
                  double voxelSize,
                  double velocityVoxelScale,
                  const std::string& name,
                  const std::atomic<bool>* cancelled)
{
    std::unique_ptr<SparseTileField> field;
    try {
        field.reset(new SparseTileField(voxelSize, { 0., 0., 0. }, velocityVoxelScale));
    } catch (const std::invalid_argument&) {
        return field;
    }
    std::vector<GeoVDBGridBaseConstPtr> grids;
    GeoVDBGridBaseConstPtr values;
    solved.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (solved.primitiveType(prim) != eGeoPrimitiveVDB) {
            return;
        }
        const GeoVDBGridBaseConstPtr& grid = geoVDBGrid(solved, prim);
        const std::string_view gridName = geoVDBName(solved, prim);
        if (!values && (gridName == name)) {
            values = grid;
        } else if (gridName != kSparseTileVelocityGridName) {
            grids.push_back(grid);
        }
    });
    const openvdb::FloatGrid::ConstPtr scalar = values ? openvdb::gridConstPtrCast<openvdb::FloatGrid>(values) : openvdb::FloatGrid::ConstPtr();
    if (!scalar) {
        return std::unique_ptr<SparseTileField>();
    }
    std::string error;
    if (!sparseTileImportScalar(*field, field->addScalarField(name, scalar->background()), values, &error)) {
        return std::unique_ptr<SparseTileField>();
    }
    for (const GeoVDBGridBaseConstPtr& grid : grids) {
        if (cancelled && cancelled->load(std::memory_order_relaxed)) {
            return std::unique_ptr<SparseTileField>();
        }
        if (!openvdb::gridConstPtrCast<openvdb::FloatGrid>(grid) && !openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(grid)) {
            continue;
        }
        if (!sparseTileImportTiles(*field, grid, &error)) {
            return std::unique_ptr<SparseTileField>();
        }
    }

    return field;
}

} // anonymous namespace

struct PyroSolver::Resident {
    GeoSimSeries series;
    int frame = 0;
    // Keeps the GPU runtime the device buffers of the members below belong to from being recreated.
    // Declared before them, so that it is destroyed after them.
    std::shared_ptr<void> gpuHold;
    std::unique_ptr<PyroStepper> stepper;
    // The microsolvers' side inputs on the simulation's tiles.
    PyroSideInputCache sideInputs;
    // What the last frame's step reported, shown until the next one reports, and whether as a warning.
    std::vector<std::string> stepNotes;
    bool stepWarning = false;
    GeoDetailConstPtr output;
    // Minimal GPU's sources, prepared once per source frame: the cycle repeats them.
    std::map<int, std::shared_ptr<const std::vector<PyroPreparedSource>>> sources;
    std::map<int, std::vector<std::string>> missing;
    // The collider of the last collision frame, kept while the frame and its build settings hold.
    PyroColliderCache colliderCache;
    bool colliderBuilt = false;
    int colliderFrame = 0;
    ColliderKey colliderKey;
    PyroColliderFramePtr collider;
    std::vector<std::string> colliderNotes;
};

struct PyroSolver::GpuChoice {
    gpu::GpuRuntime* runtime = nullptr;
    std::shared_ptr<void> hold;
    std::string unavailable;
};

PyroSolver::PyroSolver(NodePtr node)
    : NativeEffectBase(node)
    , _sources(sourceSpec())
    , _exports(exportSpec())
    , _simCache(new GeoSimCache((std::size_t)kPyroSolverDefaultCacheMemoryMB << 20))
{
}

PyroSolver::~PyroSolver()
{
    cancelBackgroundJobs();
}

void
PyroSolver::cancelBackgroundJobs()
{
    for (const auto& job : _backgroundJobs) {
        if (job.second) {
            job.second->store(true);
        }
    }
    _backgroundJobs.clear();
}

void
PyroSolver::cancelBackgroundJob(const KnobI* key)
{
    const auto superseded = _backgroundJobs.find(key);
    if (superseded == _backgroundJobs.end()) {
        return;
    }
    if (superseded->second) {
        superseded->second->store(true);
    }
    _backgroundJobs.erase(superseded);
}

std::shared_ptr<std::atomic<bool>>
PyroSolver::startBackgroundJob(const KnobI* key)
{
    cancelBackgroundJob(key);
    const std::shared_ptr<std::atomic<bool>> job = std::make_shared<std::atomic<bool>>(false);
    _backgroundJobs[key] = job;

    return job;
}

bool
PyroSolver::endBackgroundJob(const KnobI* key,
                             const std::shared_ptr<std::atomic<bool>>& job)
{
    const auto it = _backgroundJobs.find(key);
    if ((it == _backgroundJobs.end()) || (it->second != job)) {
        return false;
    }
    _backgroundJobs.erase(it);

    return true;
}

void
PyroSolver::quitBackgroundWork(bool blocking)
{
    NativeEffectBase::quitBackgroundWork(blocking);
    cancelBackgroundJobs();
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

    // Saved with the project and hashed into the solve, so a reset still holds after a reopen
    // while checkpoints written since it keep matching.
    KnobIntPtr simulationEpoch = createKnob<KnobInt>(tr("Simulation Epoch").toStdString());
    simulationEpoch->setName(kPyroSolverParamSimulationEpoch);
    simulationEpoch->setAnimationEnabled(false);
    simulationEpoch->setEvaluateOnChange(false);
    simulationEpoch->setSecretByDefault(true);
    simulationEpoch->setHintToolTip(tr("Counts the resets of the simulation; solved frames and checkpoints from another count are not reused.").toStdString());
    setup->addKnob(simulationEpoch);
    _simulationEpoch = simulationEpoch;

    KnobIntPtr startFrame = createKnob<KnobInt>(tr("Start Frame").toStdString());
    startFrame->setName(kPyroSolverParamStartFrame);
    startFrame->setAnimationEnabled(false);
    startFrame->setHintToolTip(tr("The first frame solved, from an empty field. Before it the output is empty.").toStdString());
    startFrame->setDefaultValue(1);
    setup->addKnob(startFrame);
    _startFrame = startFrame;

    initializeSetupKnobs(setup);
    initializeCheckpointKnobs(setup);

    KnobPagePtr bounds = createKnob<KnobPage>(tr("Bounds").toStdString());
    initializeBoundsKnobs(bounds);

    KnobPagePtr sourcing = createKnob<KnobPage>(tr("Sourcing").toStdString());
    initializeSourcingKnobs(sourcing);

    KnobPagePtr collision = createKnob<KnobPage>(tr("Collision").toStdString());
    initializeCollisionKnobs(collision);

    initializeCombustionKnobs(createKnob<KnobPage>(tr("Combustion").toStdString()));
    initializeSimulationKnobs(createKnob<KnobPage>(tr("Simulation").toStdString()));

    KnobPagePtr advanced = createKnob<KnobPage>(tr("Advanced").toStdString());
    initializeAdvancedKnobs(advanced);

    KnobPagePtr output = createKnob<KnobPage>(tr("Output").toStdString());
    (void)_exports.create(this, output);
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
                                    tr("The GPU solves a frame when one is available and the field has at least 65536 active voxels.").toStdString()));
    gpuModes.push_back(ChoiceOption("on", tr("On").toStdString(),
                                    tr("The GPU solves every frame. Without a usable GPU the CPU does, with a warning.").toStdString()));
    gpuModes.push_back(ChoiceOption("off", tr("Off").toStdString(), tr("The CPU solves every frame.").toStdString()));
    _useGpu = geoAddChoiceKnob(this, page, tr("Use Gpu").toStdString(), kPyroSolverParamUseGpu,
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
                                                 tr("The most substeps a global substep is split into to keep within Cfl Condition. "
                                                    "Minimal GPU always takes this many.")
                                                     .toStdString());
    maxSubsteps->setMinimum(1);
    maxSubsteps->setDisplayMinimum(1);
    maxSubsteps->setDisplayMaximum(10);
    maxSubsteps->setDefaultValue(1);
    _maxSubsteps = maxSubsteps;

    _cflCondition = geoAddDoubleKnob(this, page, tr("Cfl Condition").toStdString(), kPyroSolverParamCflCondition,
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
PyroSolver::initializeCheckpointKnobs(const KnobPagePtr& page)
{
    // None of these change what is solved, so they stay out of the simulation hash: turning
    // checkpoints on or moving them keeps every solved frame.
    const PyroCheckpointSettings defaults;
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(this, tr("Checkpoints").toStdString());
    group->setName(kPyroSolverParamCheckpoints);
    page->addKnob(group);

    KnobBoolPtr save = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamSaveCheckpoints), kPyroSolverParamSaveCheckpoints,
                                      tr("Writes the whole state of the simulation every Checkpoint Interval frames to Checkpoint Folder. "
                                         "When the solved frames are no longer in memory, as after reopening the project, the "
                                         "simulation goes on from the newest checkpoint at or before the frame asked for, instead "
                                         "of solving again from Start Frame. A checkpoint saved with other settings or inputs is "
                                         "ignored.")
                                          .toStdString(),
                                      defaults.save);
    save->setHashExempt(true);
    (void)group->addKnob(save);
    _saveCheckpoints = save;

    KnobStringPtr baseName = geoAddStringKnob(this, page, tr("Checkpoint Base Name").toStdString(),
                                              kPyroSolverParamCheckpointBaseName,
                                              tr("The start of each checkpoint's file name: <Checkpoint Base Name>.v<Checkpoint Version>.<frame>.ngeo.").toStdString(),
                                              defaults.baseName);
    baseName->setHashExempt(true);
    (void)group->addKnob(baseName);
    _checkpointBaseName = baseName;

    KnobPathPtr folder = geoAddKnob<KnobPath>(this, page, tr("Checkpoint Folder").toStdString(), kPyroSolverParamCheckpointFolder,
                                              tr("The folder the checkpoints are written to, created when missing. Project path "
                                                 "variables such as [Project] are expanded.")
                                                  .toStdString());
    folder->setMultiPath(false);
    folder->setHashExempt(true);
    (void)group->addKnob(folder);
    _checkpointFolder = folder;

    KnobIntPtr version = geoAddKnob<KnobInt>(this, page, tr("Checkpoint Version").toStdString(),
                                             kPyroSolverParamCheckpointVersion,
                                             tr("The version in the file names, so a new series of checkpoints can be written beside "
                                                "an earlier one.")
                                                 .toStdString());
    version->setHashExempt(true);
    version->setMinimum(0);
    version->setDisplayMinimum(0);
    version->setDisplayMaximum(100);
    version->setDefaultValue(defaults.version);
    (void)group->addKnob(version);
    _checkpointVersion = version;

    KnobIntPtr trail = geoAddKnob<KnobInt>(this, page, labelOf(kPyroSolverParamCheckpointTrailLength), kPyroSolverParamCheckpointTrailLength,
                                           tr("How many of the newest checkpoints are kept; older ones are deleted as new ones are "
                                              "written. 0 keeps every checkpoint.")
                                               .toStdString());
    trail->setHashExempt(true);
    trail->setMinimum(0);
    trail->setDisplayMinimum(0);
    trail->setDisplayMaximum(10);
    trail->setDefaultValue(defaults.trailLength);
    (void)group->addKnob(trail);
    _checkpointTrailLength = trail;

    KnobIntPtr interval = geoAddKnob<KnobInt>(this, page, labelOf(kPyroSolverParamCheckpointInterval), kPyroSolverParamCheckpointInterval,
                                              tr("A checkpoint is written every this many solved frames, counted from Start Frame.").toStdString());
    interval->setHashExempt(true);
    interval->setMinimum(1);
    interval->setDisplayMinimum(1);
    interval->setDisplayMaximum(50);
    interval->setDefaultValue(defaults.interval);
    (void)group->addKnob(interval);
    _checkpointInterval = interval;

    KnobStringPtr status = geoAddStringKnob(this, page, labelOf(kPyroSolverParamCheckpointStatus), kPyroSolverParamCheckpointStatus,
                                            tr("The last checkpoint this session wrote, and the checkpoint frames in Checkpoint "
                                               "Folder under the current Base Name and Version. Frames saved by another "
                                               "simulation, or by this one before an edit to the solve, are reported stale "
                                               "and are never resumed from.")
                                                .toStdString(),
                                            "none on disk");
    status->setAsLabel();
    status->setEvaluateOnChange(false);
    status->setIsPersistent(false);
    (void)group->addKnob(status);
    _checkpointStatus = status;
} // PyroSolver::initializeCheckpointKnobs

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
                                           "surroundings simulated. flame is skipped while Create Flame Field is off.")
                                                .toStdString()
                                            + sparseOnly,
                                        std::string(kPyroDensityField) + " " + kPyroFlameField);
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

RepeatedBlockSpec
PyroSolver::sourceSpec()
{
    typedef RepeatedKnobSpec::Type Type;
    RepeatedBlockSpec spec;
    spec.countName = kPyroSolverParamNumberOfSources;
    spec.countLabel = tr("Number Of Sources").toStdString();
    spec.countHint = tr("How many entries the Source Volumes list has. Each merges volumes of Volumes For Sourcing into a "
                        "field, in list order, at every substep.")
                         .toStdString();
    spec.countDefault = 2;
    spec.countMinimum = 0;
    spec.countMaximum = 64;
    spec.groupStem = kPyroSolverSourceGroup;
    spec.groupLabel = tr("Source").toStdString();
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;

    RepeatedKnobSpec activation = repeatedKnob(Type::Bool, kPyroSolverSourceActivation, tr("Activation"),
                                               tr("Turns the entry off without deleting its settings."), 1.);
    activation.animates = true;
    spec.knobs.push_back(activation);

    RepeatedKnobSpec operation = repeatedKnob(Type::Choice, kPyroSolverSourceOperation, tr("Operation"),
                                              tr("How the source value s merges with the field value f."), (double)PyroSourceOperation::eMaximum);
    operation.choices = {
        option("copy", tr("Copy"), tr("f = s.")),
        option("add", tr("Add"), tr("f = f + s.")),
        option("subtract", tr("Subtract"), tr("f = f - s.")),
        option("multiply", tr("Multiply"), tr("f = f * s.")),
        option("divide", tr("Divide"), tr("f = f / s, where s is not 0.")),
        option("maximum", tr("Maximum"), tr("f = max(f, s).")),
        option("minimum", tr("Minimum"), tr("f = min(f, s).")),
        option("average", tr("Average"), tr("f = (f + s) / 2.")),
        option("pull", tr("Pull"), tr("f moves toward s at Acceleration Strength where s is larger, at Deceleration Strength where it is smaller.")),
        option("blend", tr("Blend"), tr("f = (s * v + f * w) / (v + w), v read from Source Weight and w from Target Weight, which then gains v.")),
        option("none", tr("None"), tr("Leaves the field alone.")),
    };
    operation.configure = [](const KnobIPtr& knob, int block) {
        if (const KnobChoicePtr k = std::dynamic_pointer_cast<KnobChoice>(knob)) {
            k->setDefaultValue((int)sourceDefaults(block).operation);
        }
    };
    spec.knobs.push_back(operation);

    RepeatedKnobSpec rank = repeatedKnob(Type::Choice, kPyroSolverSourceRank, tr("Source Rank"),
                                         tr("Whether the entry merges a scalar or a vector. A vector source is one vector volume or "
                                            "three scalar volumes for x, y and z; its target is a vector field, or vel for the velocity."),
                                         (double)PyroSourceRank::eScalar);
    rank.choices = { option("scalar", tr("Scalar")), option("vector", tr("Vector")) };
    rank.configure = [](const KnobIPtr& knob, int block) {
        if (const KnobChoicePtr k = std::dynamic_pointer_cast<KnobChoice>(knob)) {
            k->setDefaultValue((int)sourceDefaults(block).rank);
        }
    };
    spec.knobs.push_back(rank);

    const auto namedDefault = [](const KnobIPtr& knob, int block) {
        if (const KnobStringPtr k = std::dynamic_pointer_cast<KnobString>(knob)) {
            k->setDefaultValue(sourceDefaults(block).volume);
        }
    };
    RepeatedKnobSpec volume = repeatedString(kPyroSolverSourceVolume, tr("Source Volume"),
                                             tr("The name of the VDB primitives of Volumes For Sourcing to merge; primitives of the same "
                                                "name add up. For the vector rank, three names separated by spaces read x, y and z from "
                                                "scalar volumes. A name the input lacks is skipped, and named in the node's message."),
                                             kPyroDensityField);
    volume.configure = namedDefault;
    spec.knobs.push_back(volume);

    RepeatedKnobSpec target = repeatedString(kPyroSolverSourceTargetField, tr("Target Field"),
                                             tr("The simulation field the source merges into; vel is the velocity. A field the "
                                                "simulation lacks is created, 0 everywhere, and output."),
                                             kPyroDensityField);
    target.configure = namedDefault;
    spec.knobs.push_back(target);

    spec.knobs.push_back(repeatedString(kPyroSolverSourceWeight, tr("Source Weight"),
                                        tr("Blend only: the scalar volume of Volumes For Sourcing weighting the source."), std::string()));
    spec.knobs.push_back(repeatedString(kPyroSolverSourceTargetWeight, tr("Target Weight"),
                                        tr("Blend only: the scalar field weighting the target. It gains the source weight at every "
                                           "substep, and is created when the simulation lacks it."),
                                        std::string()));

    RepeatedKnobSpec scale = repeatedKnob(Type::Double, kPyroSolverSourceScale, tr("Source Scale"),
                                          tr("Multiplies the source before it merges."), 1.);
    scale.displayMinimum = 0.;
    scale.displayMaximum = 10.;
    spec.knobs.push_back(scale);

    spec.knobs.push_back(repeatedKnob(Type::Bool, kPyroSolverSourceUseTimestep, tr("Use Timestep"),
                                      tr("Also multiplies the source by the substep's length in frames at 24 frames per second, so "
                                         "that what Add puts in per second does not depend on the substeps or the frame rate."),
                                      0.));

    const auto strength = [](const char* stem, const QString& label, const QString& hint, double def) {
        RepeatedKnobSpec k = repeatedKnob(Type::Double, stem, label, hint, def);
        k.minimum = 0.;
        k.displayMinimum = 0.;
        k.displayMaximum = 10.;

        return k;
    };
    spec.knobs.push_back(strength(kPyroSolverSourceAccelerationStrength, tr("Acceleration Strength"),
                                  tr("Pull only: how fast the field moves toward a larger source. At 1 it closes 1 - 1/e of the gap "
                                     "per 1/24 second."),
                                  1.));
    spec.knobs.push_back(strength(kPyroSolverSourceDecelerationStrength, tr("Deceleration Strength"),
                                  tr("Pull only: how fast the field moves toward a smaller source; 0 never slows it."), 0.));
    spec.knobs.push_back(strength(kPyroSolverSourceDirectionStrength, tr("Direction Strength"),
                                  tr("Pull on vectors only: above 0, the vector's length is pulled by the acceleration and "
                                     "deceleration strengths, and its direction turns toward the source's at this strength."),
                                  0.));

    spec.knobs.push_back(repeatedKnob(Type::Bool, kPyroSolverSourceUseVectorLength, tr("Use Vector Length"),
                                      tr("Maximum and Minimum on vectors: keep the longer or shorter vector, rather than comparing "
                                         "each component."),
                                      0.));
    spec.knobs.push_back(repeatedKnob(Type::Bool, kPyroSolverSourceAvoidNegatives, tr("Avoid Negatives"),
                                      tr("Subtract only: stops at 0 rather than going negative."), 0.));

    return spec;
} // PyroSolver::sourceSpec

void
PyroSolver::initializeSourcingKnobs(const KnobPagePtr& page)
{
    _limitSourceRange = geoAddBoolKnob(this, page, tr("Limit Source Range").toStdString(), kPyroSolverParamLimitSourceRange,
                                       tr("Sources only some frames of the input, as Range Type says. "
                                          "Minimal GPU always does, cycling the range so its sources are prepared only once.")
                                           .toStdString(),
                                       false);

    std::vector<ChoiceOption> types;
    types.push_back(option("staticFrame", tr("Static Frame"), tr("Every frame takes its sources from the input at Frame.")));
    types.push_back(option("frameRange", tr("Frame Range"),
                           tr("Frames take their sources from the input at the same frame within Source Frame Range, and "
                              "none for the rest of each cycle of Cycle Length frames.")));
    _rangeType = geoAddChoiceKnob(this, page, tr("Range Type").toStdString(), kPyroSolverParamRangeType,
                                  tr("Which input frames the sources come from.").toStdString(), types,
                                  (int)PyroSourceRangeType::eFrameRange);

    KnobIntPtr frame = geoAddKnob<KnobInt>(this, page, tr("Frame").toStdString(), kPyroSolverParamFrame,
                                           tr("The input frame every frame takes its sources from.").toStdString());
    frame->setDefaultValue(1);
    _frame = frame;

    KnobIntPtr range = AppManager::createKnob<KnobInt>(this, tr("Source Frame Range").toStdString(), 2);
    range->setName(kPyroSolverParamSourceFrameRange);
    range->setHintToolTip(tr("The first and last frames sourced in each cycle.").toStdString());
    range->setAnimationEnabled(false);
    range->setDefaultValue(1, 0);
    range->setDefaultValue(24, 1);
    page->addKnob(range);
    _sourceFrameRange = range;

    KnobIntPtr cycle = geoAddKnob<KnobInt>(this, page, tr("Cycle Length").toStdString(), kPyroSolverParamCycleLength,
                                           tr("The frames after which Source Frame Range repeats, counted from its first frame: "
                                              "a range of 1 to 6 with a cycle of 120 sources frames 1 to 6, 121 to 126 and so on.")
                                               .toStdString());
    cycle->setDefaultValue(24);
    cycle->setMinimum(1);
    cycle->setDisplayMinimum(1);
    cycle->setDisplayMaximum(240);
    _cycleLength = cycle;

    _sourceInstances = geoAddBoolKnob(this, page, tr("Source Instances").toStdString(), kPyroSolverParamSourceInstances,
                                      tr("Copies every source volume to each point of Volumes For Sourcing that no VDB primitive "
                                         "uses, placed by its P and turned by its orient about its pivot when it has them. "
                                         "Copies overlapping add up. Without such points nothing is sourced.")
                                          .toStdString(),
                                      false);

    (void)_sources.create(this, page);
} // PyroSolver::initializeSourcingKnobs

void
PyroSolver::initializeCollisionKnobs(const KnobPagePtr& page)
{
    const PyroCollisionSettings defaults;
    const auto addGroup = [this, &page](const char* name, const QString& label, bool open) {
        KnobGroupPtr group = AppManager::createKnob<KnobGroup>(this, label.toStdString());
        group->setName(name);
        group->setDefaultValue(open);
        page->addKnob(group);

        return group;
    };
    // Negative values mean something here, so these have no hard minimum.
    const auto addSignedDouble = [this, &page](const char* name, const QString& hint, double value, double displayMinimum, double displayMaximum) {
        KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(this, labelOf(name));
        knob->setName(name);
        knob->setHintToolTip(hint.toStdString());
        knob->setDefaultValue(value);
        knob->setDisplayMinimum(displayMinimum);
        knob->setDisplayMaximum(displayMaximum);
        page->addKnob(knob);

        return knob;
    };

    KnobGroupPtr range = addGroup("collisionRange", tr("Collision Range"), false);
    KnobBoolPtr limit = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamLimitCollisionRange), kPyroSolverParamLimitCollisionRange,
                                       tr("Collides only with some frames of Volumes Or Geometry For Collision, as Collision "
                                          "Range Type says. Off, every frame collides with the input at the same frame.")
                                           .toStdString(),
                                       false);
    (void)range->addKnob(limit);
    _limitCollisionRange = limit;

    std::vector<ChoiceOption> rangeTypes;
    rangeTypes.push_back(option("staticFrame", tr("Static Frame"), tr("Every frame collides with the input at Collision Frame.")));
    rangeTypes.push_back(option("frameRange", tr("Frame Range"),
                                tr("Frames collide with the input at the same frame within Collision Frame Range, and with "
                                   "nothing for the rest of each cycle of Collision Cycle Length frames.")));
    KnobChoicePtr rangeType = geoAddChoiceKnob(this, page, labelOf(kPyroSolverParamCollisionRangeType), kPyroSolverParamCollisionRangeType,
                                               tr("Which input frames the colliders come from.").toStdString(), rangeTypes,
                                               (int)PyroSourceRangeType::eFrameRange);
    (void)range->addKnob(rangeType);
    _collisionRangeType = rangeType;

    KnobIntPtr frame = geoAddKnob<KnobInt>(this, page, labelOf(kPyroSolverParamCollisionFrame), kPyroSolverParamCollisionFrame,
                                           tr("The input frame every frame collides with.").toStdString());
    frame->setDefaultValue(1);
    (void)range->addKnob(frame);
    _collisionFrame = frame;

    KnobIntPtr frameRange = AppManager::createKnob<KnobInt>(this, labelOf(kPyroSolverParamCollisionFrameRange), 2);
    frameRange->setName(kPyroSolverParamCollisionFrameRange);
    frameRange->setHintToolTip(tr("The first and last input frames collided with in each cycle.").toStdString());
    frameRange->setAnimationEnabled(false);
    frameRange->setDefaultValue(1, 0);
    frameRange->setDefaultValue(24, 1);
    page->addKnob(frameRange);
    (void)range->addKnob(frameRange);
    _collisionFrameRange = frameRange;

    KnobIntPtr cycle = geoAddKnob<KnobInt>(this, page, labelOf(kPyroSolverParamCollisionCycleLength), kPyroSolverParamCollisionCycleLength,
                                           tr("The frames after which Collision Frame Range repeats, counted from its first frame. "
                                              "Frames past the range's end in each cycle have no collider.")
                                               .toStdString());
    cycle->setDefaultValue(24);
    cycle->setMinimum(1);
    cycle->setDisplayMinimum(1);
    cycle->setDisplayMaximum(240);
    (void)range->addKnob(cycle);
    _collisionCycleLength = cycle;

    KnobGroupPtr source = addGroup("sourceCollision", tr("Source Collision"), true);
    std::vector<ChoiceOption> types;
    types.push_back(option("geometry", tr("Collision Geometry"),
                           tr("Polygons are turned into a solid at Collision Voxel Size; a distance VDB on the input is "
                              "used as it is. Open meshes collide as a thin shell around their surface.")));
    types.push_back(option("source", tr("Collision Source"),
                           tr("The input's distance VDB, the one named surface first, is the solid. Its velocity comes from "
                              "a VDB named v, or else from the nearest point carrying v.")));
    types.push_back(option("sdfVolumeVelocity", tr("SDF + Volume Velocity"),
                           tr("The VDB named Collision Sdf is the solid and the VDB named Collision Velocity Volume its "
                              "velocity.")));
    KnobChoicePtr type = geoAddChoiceKnob(this, page, labelOf(kPyroSolverParamCollisionType), kPyroSolverParamCollisionType,
                                          tr("How Volumes Or Geometry For Collision becomes a solid the smoke flows around.").toStdString(),
                                          types, (int)defaults.type);
    (void)source->addKnob(type);
    _collisionType = type;

    KnobDoublePtr voxelSize = geoAddDoubleKnob(this, page, labelOf(kPyroSolverParamCollisionVoxelSize), kPyroSolverParamCollisionVoxelSize,
                                               tr("The voxel size polygons are turned into a solid at, in world units. 0 takes "
                                                  "Voxel Size. Smaller keeps thin parts of the collider; larger is faster.")
                                                   .toStdString(),
                                               0., 0., 1.);
    (void)source->addKnob(voxelSize);
    _collisionVoxelSize = voxelSize;

    KnobDoublePtr offset = addSignedDouble(kPyroSolverParamCollisionOffset,
                                           tr("Grows the colliders by this distance in world units; negative values shrink them."),
                                           defaults.offset, -1., 1.);
    (void)source->addKnob(offset);
    _collisionOffset = offset;

    KnobDoublePtr velocityScale = addSignedDouble(kPyroSolverParamCollisionVelocityScale,
                                                  tr("Multiplies the colliders' velocity: 0 treats moving colliders as still, "
                                                     "higher values push the smoke harder."),
                                                  defaults.velocityScale, 0., 2.);
    (void)source->addKnob(velocityScale);
    _collisionVelocityScale = velocityScale;

    KnobStringPtr sdf = geoAddStringKnob(this, page, labelOf(kPyroSolverParamCollisionSdf), kPyroSolverParamCollisionSdf,
                                         tr("The name of the distance VDB SDF + Volume Velocity collides with.").toStdString(), defaults.sdfName);
    (void)source->addKnob(sdf);
    _collisionSdf = sdf;

    KnobStringPtr velocityVolume = geoAddStringKnob(this, page, labelOf(kPyroSolverParamCollisionVelocityVolume), kPyroSolverParamCollisionVelocityVolume,
                                                    tr("The name of the vector VDB SDF + Volume Velocity takes the colliders' velocity "
                                                       "from. Without it the colliders are still, unless Use Volume Velocity For "
                                                       "Collisions is on.")
                                                        .toStdString(),
                                                    defaults.velocityName);
    (void)source->addKnob(velocityVolume);
    _collisionVelocityVolume = velocityVolume;

    KnobBoolPtr deforming = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamCollisionDeformingGeometry), kPyroSolverParamCollisionDeformingGeometry,
                                           tr("Reads the colliders again every frame, so they can move and change shape. Off, they "
                                              "are built once, from the first frame collided with, which is faster for a "
                                              "collider that never moves.")
                                               .toStdString(),
                                           defaults.useDeformingGeometry);
    (void)source->addKnob(deforming);
    _collisionDeformingGeometry = deforming;

    KnobGroupPtr planes = addGroup("groundPlanes", tr("Ground Planes"), true);
    std::vector<ChoiceOption> modes;
    modes.push_back(option("open", tr("Open"), tr("No wall on this axis.")));
    modes.push_back(option("closedBelow", tr("Closed Below"), tr("Everything below the position on this axis is solid.")));
    modes.push_back(option("closedAbove", tr("Closed Above"), tr("Everything above the position on this axis is solid.")));
    const char* const modeNames[3] = { kPyroSolverParamCollisionXGroundPlane, kPyroSolverParamCollisionYGroundPlane, kPyroSolverParamCollisionZGroundPlane };
    const char* const positionNames[3] = { kPyroSolverParamCollisionXGroundPlanePosition, kPyroSolverParamCollisionYGroundPlanePosition,
                                           kPyroSolverParamCollisionZGroundPlanePosition };
    const char* const axes[3] = { "X", "Y", "Z" };
    for (std::size_t a = 0; a < 3; ++a) {
        KnobChoicePtr mode = geoAddChoiceKnob(this, page, labelOf(modeNames[a]), modeNames[a],
                                              tr("A flat wall across the simulation at a %1 position, which the smoke cannot cross. "
                                                 "Works without anything connected to Volumes Or Geometry For Collision.")
                                                  .arg(QString::fromUtf8(axes[a]))
                                                  .toStdString(),
                                              modes, (int)PyroGroundPlaneMode::eOpen);
        (void)planes->addKnob(mode);
        _groundPlane[a] = mode;

        KnobDoublePtr position = addSignedDouble(positionNames[a], tr("The %1 coordinate of the wall, in world units.").arg(QString::fromUtf8(axes[a])), 0., -10., 10.);
        (void)planes->addKnob(position);
        _groundPlanePosition[a] = position;
    }

    KnobGroupPtr mask = addGroup("advancedCollisionMask", tr("Advanced Collision Mask"), false);
    KnobBoolPtr build = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamBuildCollisionMask), kPyroSolverParamBuildCollisionMask,
                                       tr("Builds the collision field (the distance to the nearest collider, negative inside) and "
                                          "the collisionvel field (the colliders' velocity) from Volumes Or Geometry For "
                                          "Collision. Off, the input is ignored; the ground planes still apply.")
                                           .toStdString(),
                                       true);
    (void)mask->addKnob(build);
    _buildCollisionMask = build;

    KnobBoolPtr limitBandwidth = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamLimitCollisionBandwidth), kPyroSolverParamLimitCollisionBandwidth,
                                                tr("Works out the collision fields only within Collision Bandwidth of the colliders' "
                                                   "surface. Off, every voxel takes its true distance, which is slower.")
                                                    .toStdString(),
                                                defaults.limitBandwidth);
    (void)mask->addKnob(limitBandwidth);
    _limitCollisionBandwidth = limitBandwidth;

    KnobDoublePtr bandwidth = geoAddDoubleKnob(this, page, labelOf(kPyroSolverParamCollisionBandwidth), kPyroSolverParamCollisionBandwidth,
                                               tr("How far from the colliders' surface the collision fields are worked out, in voxels.").toStdString(),
                                               defaults.bandwidth, 1., 10.);
    (void)mask->addKnob(bandwidth);
    _collisionBandwidth = bandwidth;

    KnobBoolPtr pointVelocity = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamUsePointVelocityForCollisions), kPyroSolverParamUsePointVelocityForCollisions,
                                               tr("Moves the colliders' surface with the velocity of their points: their v attribute, "
                                                  "or else how far they move from the frame before.")
                                                   .toStdString(),
                                               defaults.usePointVelocity);
    (void)mask->addKnob(pointVelocity);
    _usePointVelocityForCollisions = pointVelocity;

    KnobBoolPtr volumeVelocity = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamUseVolumeVelocityForCollisions), kPyroSolverParamUseVolumeVelocityForCollisions,
                                                tr("When the colliders carry no velocity, works one out from how their surface moves "
                                                   "between frames. Only motion across the surface counts, so a spinning ball reads "
                                                   "as still.")
                                                    .toStdString(),
                                                defaults.useVolumeVelocity);
    (void)mask->addKnob(volumeVelocity);
    _useVolumeVelocityForCollisions = volumeVelocity;

    KnobBoolPtr nonSdf = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamCollideWithNonSdf), kPyroSolverParamCollideWithNonSdf,
                                        tr("Collides with fog VDBs too, their surface being where they cross 0.5. Off, they are "
                                           "left out.")
                                            .toStdString(),
                                        defaults.collideWithNonSdf);
    (void)mask->addKnob(nonSdf);
    _collideWithNonSdf = nonSdf;

    KnobGroupPtr correction = addGroup("collisionCorrection", tr("Collision Correction"), false);
    KnobBoolPtr correct = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamCorrectCollisions), kPyroSolverParamCorrectCollisions,
                                         tr("After each step, clears the Fields To Correct inside the colliders and past closed "
                                            "ground planes, so no smoke shows inside them. Off, they are left as they are; the "
                                            "flow is kept out of the colliders either way.")
                                             .toStdString(),
                                         true);
    (void)correction->addKnob(correct);
    _correctCollisions = correct;

    KnobStringPtr fields = geoAddStringKnob(this, page, labelOf(kPyroSolverParamFieldsToCorrect), kPyroSolverParamFieldsToCorrect,
                                            tr("The fields, separated by spaces, Correct Collisions clears inside the colliders. "
                                               "Names of fields the simulation lacks are skipped.")
                                                .toStdString(),
                                            std::string(kPyroDensityField) + " " + kPyroTemperatureField + " " + kPyroFlameField);
    (void)correction->addKnob(fields);
    _fieldsToCorrect = fields;
} // PyroSolver::initializeCollisionKnobs

void
PyroSolver::initializeAdvancedKnobs(const KnobPagePtr& page)
{
    const auto mirror = [&](const QString& label, const char* name, const QString& hint, bool defaultValue) {
        KnobBoolPtr k = geoAddBoolKnob(this, page, label.toStdString(), name, hint.toStdString(), defaultValue);
        k->setHashExempt(true);
        k->setIsPersistent(false);
        k->setAnimationEnabled(false);
        k->setAllDimensionsEnabled(false);

        return k;
    };
    _minimalGpuSolve = mirror(tr("Minimal Gpu Solve"), kPyroSolverParamMinimalGpuSolve,
                              tr("On when Simulation Type is Minimal GPU. Change it with Simulation Type on the Setup page."), false);
    _enableSparseSolving = mirror(tr("Enable Sparse Solving"), kPyroSolverParamEnableSparseSolving,
                                  tr("On when Simulation Type is Sparse. Change it with Simulation Type on the Setup page."), true);

    _quantizeToMaxSubsteps = geoAddBoolKnob(this, page, tr("Quantize To Max Substeps").toStdString(), kPyroSolverParamQuantizeToMaxSubsteps,
                                            tr("Makes every substep last a whole number of 1 / Max Substeps of the global substep, "
                                               "so substeps land on the same times whatever the velocity: with Max Substeps 4, "
                                               "3 substeps last 1/4, 2/4 and 1/4.")
                                                .toStdString(),
                                            false);

    KnobIntPtr frames = geoAddKnob<KnobInt>(this, page, tr("Frames Before Solve").toStdString(), kPyroSolverParamFramesBeforeSolve,
                                            tr("The frames from Start Frame that only source and resize, without combustion, "
                                               "microsolvers, advection or projection, so the sources fill the field before it moves.")
                                                .toStdString());
    frames->setDefaultValue(0);
    frames->setMinimum(0);
    frames->setDisplayMinimum(0);
    frames->setDisplayMaximum(48);
    frames->setAnimationEnabled(false);
    _framesBeforeSolve = frames;

    _singleVCycleForPressureProjection = geoAddBoolKnob(this, page, tr("Single V Cycle For Pressure Projection").toStdString(), kPyroSolverParamSingleVCycleForPressureProjection,
                                                        tr("Projects the velocity with one multigrid V-cycle rather than iterating to the tolerance: "
                                                           "faster, but the velocity keeps some divergence.")
                                                            .toStdString(),
                                                        false);

    std::vector<ChoiceOption> rules;
    rules.push_back(option("disabled", tr("Disabled"), tr("Nothing is reset.")));
    rules.push_back(option("newlyOccupied", tr("Newly Occupied"),
                           tr("The tiles the bounds add take the background value of the reset fields, whatever "
                              "Extrapolate Velocity Into New Tiles gave them.")));
    rules.push_back(option("newlyDeoccupied", tr("Newly Deoccupied"),
                           tr("The tiles the bounds remove. They drop their values, so they come back at the background "
                              "whatever this says.")));
    rules.push_back(option("newlyOccupiedOrDeoccupied", tr("Newly Occupied Or Deoccupied"), tr("Both.")));
    _resetRule = geoAddChoiceKnob(this, page, tr("Reset Rule").toStdString(), kPyroSolverParamResetRule,
                                  tr("Sparse only: which tiles changed by the bounds at a substep have the Fields To Reset set "
                                     "back to their background value.")
                                      .toStdString(),
                                  rules, (int)PyroResetRule::eDisabled);
    _fieldsToReset = geoAddStringKnob(this, page, tr("Fields To Reset").toStdString(), kPyroSolverParamFieldsToReset,
                                      tr("Space-separated scalar or vector field names that Reset Rule resets; vel is the velocity.")
                                          .toStdString(),
                                      std::string(kSparseTileVelocityGridName));

    initializeAdvectionKnobs(page);
} // PyroSolver::initializeAdvancedKnobs

void
PyroSolver::addAdvectSchemeKnobs(const KnobPagePtr& page,
                                 const KnobGroupPtr& group,
                                 AdvectSchemeKnobs& knobs,
                                 const char* prefix,
                                 const PyroAdvectSchemeSettings& defaults)
{
    const std::string stem = prefix;
    const auto nameOf = [&stem](const char* tail) { return stem + tail; };
    const auto labelFor = [&nameOf](const char* tail) { return labelOf(nameOf(tail).c_str()); };
    const QString where = (stem == "advection") ? tr("the fields") : tr("velocity");

    std::vector<ChoiceOption> schemes;
    schemes.push_back(option("semiLagrangian", tr("Semi-Lagrangian"), tr("One back-trace per voxel.")));
    schemes.push_back(option("modifiedMacCormack", tr("Modified MacCormack"),
                             tr("A forward trace of the semi-Lagrangian result estimates its error, half of which is added back.")));
    schemes.push_back(option("bfecc", tr("BFECC"),
                             tr("Back and forth error compensation: the source is corrected by the estimated error, then advected.")));
    KnobChoicePtr scheme = geoAddChoiceKnob(this, page, labelFor("Scheme"), nameOf("Scheme").c_str(),
                                            tr("How the values of %1 are carried along the velocity.").arg(where).toStdString(), schemes,
                                            (int)defaults.scheme);
    (void)group->addKnob(scheme);
    knobs.scheme = scheme;

    std::vector<ChoiceOption> clamps;
    clamps.push_back(option("none", tr("None"), tr("Corrected values are kept as they are.")));
    clamps.push_back(option("clamp", tr("Clamp"),
                            tr("Limited to the range of the source values the back-traced point interpolates.")));
    clamps.push_back(option("revert", tr("Revert"), tr("A value outside that range becomes the semi-Lagrangian value.")));
    KnobChoicePtr clamp = geoAddChoiceKnob(this, page, labelFor("ClampValues"), nameOf("ClampValues").c_str(),
                                           tr("What a corrected value outside the range semi-Lagrangian advection could produce "
                                              "becomes. Not used by Semi-Lagrangian.")
                                               .toStdString(),
                                           clamps, (int)defaults.clampValues);
    (void)group->addKnob(clamp);
    knobs.clampValues = clamp;

    KnobDoublePtr blend = geoAddDoubleKnob(this, page, labelFor("Blend"), nameOf("Blend").c_str(),
                                           tr("The width of the band below each clamping limit across which the corrected value "
                                              "blends into the limited one, as a fraction of the source range at the voxel. 0 "
                                              "limits sharply.")
                                               .toStdString(),
                                           defaults.blend, 0., 1.);
    (void)group->addKnob(blend);
    knobs.blend = blend;

    std::vector<ChoiceOption> traces;
    traces.push_back(option("forwardEuler", tr("Forward Euler"), tr("First order: a straight step with the current velocity.")));
    traces.push_back(option("averageOfTwo", tr("Average Of Two"),
                            tr("Second order: the mean of the velocities at both ends of an Euler step.")));
    traces.push_back(option("explicitMidpoint", tr("Explicit Midpoint"), tr("Second order: the velocity at the half-step point.")));
    traces.push_back(option("rungeKutta3", tr("Runge-Kutta 3"), tr("Third order.")));
    traces.push_back(option("rungeKutta4", tr("Runge-Kutta 4"), tr("The classic fourth-order method.")));
    KnobChoicePtr trace = geoAddChoiceKnob(this, page, labelFor("TraceMethod"), nameOf("TraceMethod").c_str(),
                                           tr("The integrator of one trace step, in increasing order of accuracy and cost.").toStdString(),
                                           traces, (int)defaults.traceMethod);
    (void)group->addKnob(trace);
    knobs.traceMethod = trace;

    KnobDoublePtr cfl = geoAddDoubleKnob(this, page, labelFor("CflCondition"), nameOf("CflCondition").c_str(),
                                         tr("A trace is split into steps of at most this many voxels, the step count taken from "
                                            "the speed where the trace starts.")
                                             .toStdString(),
                                         defaults.cflCondition, 1e-3, 10.);
    (void)group->addKnob(cfl);
    knobs.cflCondition = cfl;
}

void
PyroSolver::initializeAdvectionKnobs(const KnobPagePtr& page)
{
    const PyroAdvectSettings defaults;
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(this, tr("Advection").toStdString());
    group->setName(kPyroSolverParamAdvection);
    page->addKnob(group);

    addAdvectSchemeKnobs(page, group, _fieldAdvection, "advection", defaults.fields);

    KnobBoolPtr limitSteps = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamAdvectionLimitSteps), kPyroSolverParamAdvectionLimitSteps,
                                            tr("Caps the steps one trace is split into at Advection Max Steps, for the fields and velocity.")
                                                .toStdString(),
                                            defaults.limitSteps);
    (void)group->addKnob(limitSteps);
    _advectionLimitSteps = limitSteps;

    KnobIntPtr maxSteps = geoAddKnob<KnobInt>(this, page, labelOf(kPyroSolverParamAdvectionMaxSteps), kPyroSolverParamAdvectionMaxSteps,
                                              tr("The most steps one trace is split into.").toStdString());
    maxSteps->setMinimum(1);
    maxSteps->setDisplayMinimum(1);
    maxSteps->setDisplayMaximum(64);
    maxSteps->setDefaultValue(defaults.maxSteps);
    (void)group->addKnob(maxSteps);
    _advectionMaxSteps = maxSteps;

    KnobBoolPtr limitBatch = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamAdvectionLimitBatchSize), kPyroSolverParamAdvectionLimitBatchSize,
                                            tr("Caps how many fields share one trace at Advection Max Batch Size. Off, all of them do.")
                                                .toStdString(),
                                            defaults.limitBatchSize);
    (void)group->addKnob(limitBatch);
    _advectionLimitBatchSize = limitBatch;

    KnobIntPtr maxBatch = geoAddKnob<KnobInt>(this, page, labelOf(kPyroSolverParamAdvectionMaxBatchSize), kPyroSolverParamAdvectionMaxBatchSize,
                                              tr("The most fields that share one trace, a vector field counting as one. Velocity is "
                                                 "always advected one component at a time.")
                                                  .toStdString());
    maxBatch->setMinimum(1);
    maxBatch->setDisplayMinimum(1);
    maxBatch->setDisplayMaximum(16);
    maxBatch->setDefaultValue(defaults.maxBatchSize);
    (void)group->addKnob(maxBatch);
    _advectionMaxBatchSize = maxBatch;

    KnobStringPtr extra = geoAddStringKnob(this, page, labelOf(kPyroSolverParamAdvectionExtraFields), kPyroSolverParamAdvectionExtraFields,
                                           tr("Fields, separated by spaces, advected besides density, temperature and flame.").toStdString(),
                                           std::string());
    (void)group->addKnob(extra);
    _advectionExtraFields = extra;

    KnobBoolPtr shared = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamUseFieldAdvectionSettingsForVelocity),
                                        kPyroSolverParamUseFieldAdvectionSettingsForVelocity,
                                        tr("Advects velocity with the settings above. Off, it uses its own below.").toStdString(),
                                        defaults.velocityUsesFieldSettings);
    (void)group->addKnob(shared);
    _useFieldAdvectionSettingsForVelocity = shared;

    addAdvectSchemeKnobs(page, group, _velocityAdvection, "velocityAdvection", defaults.velocity);
} // PyroSolver::initializeAdvectionKnobs

void
PyroSolver::addRemapKnobs(const KnobPagePtr& page,
                          RemapKnobs& group,
                          const char* rangeName,
                          const char* computeName,
                          const char* remapName,
                          const char* rampName,
                          const std::string& what)
{
    const QString field = QString::fromUtf8(what.c_str());
    const PyroRemapSettings defaults;
    KnobDoublePtr range = AppManager::createKnob<KnobDouble>(this, labelOf(rangeName), 2);
    range->setName(rangeName);
    range->setHintToolTip(tr("The values of %1 mapped to 0 and 1; values outside are clamped. With both equal, values "
                             "from the first one up map to 1 and the rest to 0.")
                              .arg(field)
                              .toStdString());
    range->setDefaultValue(defaults.range[0], 0);
    range->setDefaultValue(defaults.range[1], 1);
    page->addKnob(range);
    group.range = range;

    if (computeName) {
        KnobButtonPtr compute = createKnob<KnobButton>(labelOf(computeName));
        compute->setName(computeName);
        compute->setHashExempt(true);
        compute->setHintToolTip(tr("Sets the range to the smallest and largest value of %1 over the active tiles of the "
                                   "last solved frame held in memory. With no such frame, or no active tiles, the range "
                                   "is kept.")
                                    .arg(field)
                                    .toStdString());
        page->addKnob(compute);
        group.compute = compute;
    }

    group.remap = geoAddBoolKnob(this, page, labelOf(remapName), remapName,
                                 tr("Passes %1, once mapped from the range, through the ramp below. Off uses the mapped "
                                    "value as it is.")
                                     .arg(field)
                                     .toStdString(),
                                 defaults.remap);

    KnobParametricPtr ramp = createKnob<KnobParametric>(labelOf(rampName), 1);
    ramp->setName(rampName);
    ramp->setHintToolTip(tr("The weight given to %1, by its value mapped from the range to [0, 1].").arg(field).toStdString());
    ramp->setParametricRange(0., 1.);
    ramp->setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 1.));
    for (const double key : { 0., 1. }) {
        StatusEnum stat = ramp->addControlPoint(eValueChangedReasonPluginEdited, 0, key, key, eKeyframeTypeLinear);
        Q_UNUSED(stat);
    }
    ramp->setDefaultCurvesFromCurves();
    page->addKnob(ramp);
    group.ramp = ramp;
} // PyroSolver::addRemapKnobs

void
PyroSolver::addControlKnobs(const KnobPagePtr& page,
                            ControlKnobs& group,
                            const char* useName,
                            const char* fieldName,
                            const char* rangeName,
                            const char* computeName,
                            const char* remapName,
                            const char* rampName,
                            const std::string& scaled)
{
    const QString what = QString::fromUtf8(scaled.c_str());
    const QString field = QString::fromUtf8(labelOf(fieldName).c_str());
    const PyroControlSettings defaults;
    group.use = geoAddBoolKnob(this, page, labelOf(useName), useName,
                               tr("Scales %1 in each voxel by %2, mapped from %3 and, when %4 is on, passed through %5.")
                                   .arg(what, field, QString::fromUtf8(labelOf(rangeName).c_str()), QString::fromUtf8(labelOf(remapName).c_str()),
                                        QString::fromUtf8(labelOf(rampName).c_str()))
                                   .toStdString(),
                               defaults.use);
    group.field = geoAddStringKnob(this, page, labelOf(fieldName), fieldName,
                                   tr("The scalar field that scales %1, read before this step changes any field. A field the "
                                      "solve does not hold, or a vector field, leaves %1 at full strength.")
                                       .arg(what)
                                       .toStdString(),
                                   defaults.field);
    addRemapKnobs(page, group.remap, rangeName, computeName, remapName, rampName, labelOf(fieldName));
}

void
PyroSolver::initializeCombustionKnobs(const KnobPagePtr& page)
{
    const PyroCombustionPassSettings defaults;
    _createFlameField = geoAddBoolKnob(this, page, tr("Create Flame Field").toStdString(), kPyroSolverParamCreateFlameField,
                                       tr("Adds a flame field, which sources fill and which burns away over Flame Lifespan. "
                                          "Density, temperature and expansion can be emitted from it.")
                                           .toStdString(),
                                       true);
    _flameLifespan = geoAddDoubleKnob(this, page, tr("Flame Lifespan").toStdString(), kPyroSolverParamFlameLifespan,
                                      tr("The seconds a flame of 1 takes to burn away to 0 once no longer sourced.").toStdString(),
                                      defaults.flame.flameLifespan, 1e-3, 2.);
    _emitDensityFromFlame = geoAddBoolKnob(this, page, tr("Emit Density From Flame").toStdString(), kPyroSolverParamEmitDensityFromFlame,
                                           tr("Makes burning flame leave smoke: flame mapped through Density Flame Range, times "
                                              "Density Emission Scale, is combined into density by Density Operation.")
                                               .toStdString(),
                                           defaults.emitDensity);
    std::vector<ChoiceOption> densityOperations;
    densityOperations.push_back(option("maximum", tr("Maximum"), tr("Density becomes the larger of itself and the emission.")));
    densityOperations.push_back(option("add", tr("Add"), tr("The emission is added at its value per second.")));
    _densityOperation = geoAddChoiceKnob(this, page, tr("Density Operation").toStdString(), kPyroSolverParamDensityOperation,
                                         tr("How the emission from flame combines into density.").toStdString(), densityOperations,
                                         (int)defaults.densityOperation);
    _densityEmissionScale = geoAddDoubleKnob(this, page, tr("Density Emission Scale").toStdString(), kPyroSolverParamDensityEmissionScale,
                                             tr("Scales the density emitted from flame.").toStdString(), defaults.densityScale, 0., 10.);
    addRemapKnobs(page, _densityFlame, kPyroSolverParamDensityFlameRange, kPyroSolverParamComputeDensityFlameRange,
                  kPyroSolverParamRemapDensityFlameRange, kPyroSolverParamDensityFlameRamp, tr("flame").toStdString());
    addControlKnobs(page, _densityControl, kPyroSolverParamUseDensityControlField, kPyroSolverParamDensityControlField,
                    kPyroSolverParamDensityControlRange, kPyroSolverParamComputeDensityControlRange,
                    kPyroSolverParamRemapDensityControlField, kPyroSolverParamDensityControlRamp,
                    tr("the density emitted from flame").toStdString());

    _emitTemperatureFromFlame = geoAddBoolKnob(this, page, tr("Emit Temperature From Flame").toStdString(), kPyroSolverParamEmitTemperatureFromFlame,
                                               tr("Makes burning flame heat the air: flame mapped through Temperature Flame Range, "
                                                  "times Temperature Emission Scale, is combined into temperature by Temperature "
                                                  "Operation.")
                                                   .toStdString(),
                                               defaults.emitTemperature);
    std::vector<ChoiceOption> temperatureOperations;
    temperatureOperations.push_back(option("pull", tr("Pull"), tr("Temperature below the emission is pulled up toward it at Temperature Strength.")));
    temperatureOperations.push_back(option("add", tr("Add"), tr("The emission is added at its value per second.")));
    _temperatureOperation = geoAddChoiceKnob(this, page, tr("Temperature Operation").toStdString(), kPyroSolverParamTemperatureOperation,
                                             tr("How the emission from flame combines into temperature.").toStdString(), temperatureOperations,
                                             (int)defaults.temperatureOperation);
    _temperatureStrength = geoAddDoubleKnob(this, page, tr("Temperature Strength").toStdString(), kPyroSolverParamTemperatureStrength,
                                            tr("Pull only: how fast temperature closes on the emission, closing 1 - 1/e of the gap "
                                               "per second at 1.")
                                                .toStdString(),
                                            defaults.temperatureStrength, 0., 10.);
    _temperatureEmissionScale = geoAddDoubleKnob(this, page, tr("Temperature Emission Scale").toStdString(), kPyroSolverParamTemperatureEmissionScale,
                                                 tr("Scales the temperature emitted from flame.").toStdString(), defaults.temperatureScale, 0., 10.);
    addRemapKnobs(page, _temperatureFlame, kPyroSolverParamTemperatureFlameRange, kPyroSolverParamComputeTemperatureFlameRange,
                  kPyroSolverParamRemapTemperatureFlameRange, kPyroSolverParamTemperatureFlameRamp, tr("flame").toStdString());
    addControlKnobs(page, _temperatureControl, kPyroSolverParamUseTemperatureControlField, kPyroSolverParamTemperatureControlField,
                    kPyroSolverParamTemperatureControlRange, kPyroSolverParamComputeTemperatureControlRange,
                    kPyroSolverParamRemapTemperatureControlField, kPyroSolverParamTemperatureControlRamp,
                    tr("the temperature emitted from flame").toStdString());

    _addExpansion = geoAddBoolKnob(this, page, tr("Add Expansion").toStdString(), kPyroSolverParamAddExpansion,
                                   tr("Makes burning gas push outward: flame mapped through Expansion Flame Range, times "
                                      "Flame Expansion Rate, becomes the divergence the pressure solve aims for. The expanding "
                                      "gas needs an open side of the domain to leave through.")
                                       .toStdString(),
                                   defaults.flame.addExpansion);
    _flameExpansionRate = geoAddDoubleKnob(this, page, tr("Flame Expansion Rate").toStdString(), kPyroSolverParamFlameExpansionRate,
                                           tr("The volume growth per second of a voxel of full flame, as a share of its volume.").toStdString(),
                                           defaults.flame.expansionRate, 0., 5.);
    addRemapKnobs(page, _expansionFlame, kPyroSolverParamExpansionFlameRange, nullptr,
                  kPyroSolverParamRemapExpansionFlameRange, kPyroSolverParamExpansionFlameRamp, tr("flame").toStdString());
    addControlKnobs(page, _expansionControl, kPyroSolverParamUseExpansionControlField, kPyroSolverParamExpansionControlField,
                    kPyroSolverParamExpansionControlRange, kPyroSolverParamComputeExpansionControlRange,
                    kPyroSolverParamRemapExpansionControlField, kPyroSolverParamExpansionControlRamp,
                    tr("the expansion of burning gas").toStdString());
} // PyroSolver::initializeCombustionKnobs

void
PyroSolver::initializeSimulationKnobs(const KnobPagePtr& page)
{
    _timeScale = geoAddDoubleKnob(this, page, tr("Time Scale").toStdString(), kPyroSolverParamTimeScale,
                                  tr("The simulated time a frame lasts, as a multiple of the project's frame duration: "
                                     "below 1 the smoke moves in slow motion.")
                                      .toStdString(),
                                  1., 0., 4.);

    _calculateSpeedField = geoAddBoolKnob(this, page, tr("Calculate Speed Field").toStdString(), kPyroSolverParamCalculateSpeedField,
                                          tr("Adds a speed field holding the length of the velocity at each voxel, for shading "
                                             "or as a control field.")
                                              .toStdString(),
                                          false);
    const PyroViscositySettings defaults;
    _viscosity = geoAddDoubleKnob(this, page, tr("Viscosity").toStdString(), kPyroSolverParamViscosity,
                                  tr("How thick the gas is, in world units squared per second: the velocity of neighbouring "
                                     "voxels evens out at this rate. 0 is an inviscid gas.")
                                      .toStdString(),
                                  defaults.viscosity, 0., 1.);

    initializeHourglassKnobs(page);
}

void
PyroSolver::initializeHourglassKnobs(const KnobPagePtr& page)
{
    const PyroHourglassSettings defaults;
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(this, tr("Hourglass Filtering").toStdString());
    group->setName("hourglassFiltering");
    page->addKnob(group);

    KnobDoublePtr amount = geoAddDoubleKnob(this, page, labelOf(kPyroSolverParamHourglassAmount), kPyroSolverParamHourglassAmount,
                                            tr("Smooths away the checkerboard pattern the velocity can fall into between "
                                               "neighbouring voxels, which shows as blocky, jittering detail. 1 removes it "
                                               "fully at each step; 0 turns the filtering off.")
                                                .toStdString(),
                                            defaults.amount, 0., 1.);
    amount->setMaximum(1.);
    (void)group->addKnob(amount);
    _hourglassAmount = amount;

    KnobBoolPtr scale = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamHourglassScaleByDivergence), kPyroSolverParamHourglassScaleByDivergence,
                                       tr("Filters only where the velocity expands or compresses, as much as Hourglass "
                                          "Divergence Scale times the divergence, up to Hourglass Amount, so calm "
                                          "regions keep their detail. Off filters everywhere alike.")
                                           .toStdString(),
                                       defaults.scaleByDivergence);
    (void)group->addKnob(scale);
    _hourglassScaleByDivergence = scale;

    KnobBoolPtr relative = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamHourglassUseRelativeDivergence), kPyroSolverParamHourglassUseRelativeDivergence,
                                          tr("Measures the divergence against the local speed, over one voxel, instead of "
                                             "per second, so fast and slow regions are filtered alike.")
                                              .toStdString(),
                                          defaults.relativeDivergence);
    (void)group->addKnob(relative);
    _hourglassUseRelativeDivergence = relative;

    KnobDoublePtr divergenceScale = geoAddDoubleKnob(this, page, labelOf(kPyroSolverParamHourglassDivergenceScale), kPyroSolverParamHourglassDivergenceScale,
                                                     tr("How much divergence brings the filtering to full strength: higher "
                                                        "values filter more of the flow.")
                                                         .toStdString(),
                                                     defaults.divergenceScale, 0., 10.);
    (void)group->addKnob(divergenceScale);
    _hourglassDivergenceScale = divergenceScale;

    KnobBoolPtr visualize = geoAddBoolKnob(this, page, labelOf(kPyroSolverParamVisualizeFilterStrength), kPyroSolverParamVisualizeFilterStrength,
                                           tr("Outputs the filter's strength in each voxel as the guide field %1: Hourglass "
                                              "Amount times how strongly the voxel is filtered, 0 where it is not. View it "
                                              "with a VolumeVisualize node, for instance as a slice in its Plane mode.")
                                               .arg(QString::fromUtf8(kPyroFilterStrengthField))
                                               .toStdString(),
                                           false);
    (void)group->addKnob(visualize);
    _visualizeFilterStrength = visualize;
} // PyroSolver::initializeHourglassKnobs

namespace {

PyroExportField
exportDefaults(int block)
{
    switch (block) {
    case 1:
        return { kPyroDensityField, ePyroExportVisualizationSmoke };
    case 2:
        return { kPyroTemperatureField, ePyroExportVisualizationInvisible };
    case 3:
        return { kSparseTileVelocityGridName, ePyroExportVisualizationInvisible };
    default:
        return { std::string(), ePyroExportVisualizationSmoke };
    }
}

} // anonymous namespace

RepeatedBlockSpec
PyroSolver::exportSpec()
{
    typedef RepeatedKnobSpec::Type Type;
    RepeatedBlockSpec spec;
    spec.countName = kPyroSolverParamFieldsToExport;
    spec.countLabel = tr("Fields To Export").toStdString();
    spec.countHint = tr("How many entries the Export Fields list has. Each names a field output as one VDB primitive, in "
                        "list order; a field named twice is output once, and a field the simulation lacks is skipped.")
                         .toStdString();
    spec.countDefault = 3;
    spec.countMinimum = 0;
    spec.countMaximum = 64;
    spec.groupStem = kPyroSolverExportGroup;
    spec.groupLabel = tr("Export Field").toStdString();
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;

    RepeatedKnobSpec enabled = repeatedKnob(Type::Bool, kPyroSolverExportEnabled, tr("Export"),
                                            tr("Outputs the field. Off keeps the entry without outputting it."), 1.);
    enabled.animates = false;
    spec.knobs.push_back(enabled);

    RepeatedKnobSpec field = repeatedString(kPyroSolverExportField, tr("Field"),
                                            tr("The scalar or vector field output, or vel for the velocity. Besides density and temperature "
                                               "the simulation holds flame with Create Flame Field, speed with Calculate Speed Field, divergence with Add Expansion, collision and collisionvel with a "
                                               "collider or a closed ground plane, and any field a source creates."),
                                            std::string());
    field.animates = false;
    field.configure = [](const KnobIPtr& knob, int block) {
        if (const KnobStringPtr k = std::dynamic_pointer_cast<KnobString>(knob)) {
            k->setDefaultValue(exportDefaults(block).field);
        }
    };
    spec.knobs.push_back(field);

    RepeatedKnobSpec visualization = repeatedKnob(Type::Choice, kPyroSolverExportVisualization, tr("Visualization"),
                                                  tr("How the viewer shows the field. Only the grid's class changes; its "
                                                     "values are the same either way."),
                                                  (double)ePyroExportVisualizationSmoke);
    visualization.animates = false;
    visualization.choices = {
        option("smoke", tr("Smoke"), tr("A scalar field is output as the fog volume it is solved as, which the viewer draws as smoke. "
                                        "Vector fields and the velocity are never drawn.")),
        option("invisible", tr("Invisible"), tr("A scalar field's grid class is set to unknown, so the viewer does not draw it.")),
    };
    visualization.configure = [](const KnobIPtr& knob, int block) {
        if (const KnobChoicePtr k = std::dynamic_pointer_cast<KnobChoice>(knob)) {
            k->setDefaultValue((int)exportDefaults(block).visualization);
        }
    };
    spec.knobs.push_back(visualization);

    return spec;
} // PyroSolver::exportSpec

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
    {
        const KnobBoolPtr save = _saveCheckpoints.lock();
        const bool saving = save && save->getValue();
        setKnobEnabled(_checkpointBaseName, saving);
        setKnobEnabled(_checkpointFolder, saving);
        setKnobEnabled(_checkpointVersion, saving);
        setKnobEnabled(_checkpointTrailLength, saving);
        setKnobEnabled(_checkpointInterval, saving);
    }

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
    setKnobEnabled(_resetRule, sparse);
    setKnobEnabled(_fieldsToReset, sparse);
    setKnobEnabled(_quantizeToMaxSubsteps, !minimal);
    if (const KnobBoolPtr k = _minimalGpuSolve.lock()) {
        if (k->getValue() != minimal) {
            (void)k->setValue(minimal);
        }
    }
    if (const KnobBoolPtr k = _enableSparseSolving.lock()) {
        if (k->getValue() != sparse) {
            (void)k->setValue(sparse);
        }
    }

    const KnobBoolPtr limit = _limitSourceRange.lock();
    const bool limited = minimal || (limit && limit->getValue());
    const KnobChoicePtr rangeType = _rangeType.lock();
    const bool staticFrame = rangeType && (rangeType->getValue() == (int)PyroSourceRangeType::eStaticFrame);
    setKnobEnabled(_limitSourceRange, !minimal);
    setKnobEnabled(_rangeType, limited);
    setKnobEnabled(_frame, limited && staticFrame);
    setKnobEnabled(_sourceFrameRange, limited && !staticFrame);
    setKnobEnabled(_cycleLength, limited && !staticFrame);
    for (int block = 1; block <= _sources.getBlockCount(); ++block) {
        refreshSourceKnobs(block);
    }

    const auto on = [](const KnobBoolWPtr& knob) {
        const KnobBoolPtr k = knob.lock();

        return k && k->getValue();
    };
    const bool flame = on(_createFlameField);
    const bool densityEmits = flame && on(_emitDensityFromFlame);
    setKnobEnabled(_emitDensityFromFlame, flame);
    setKnobEnabled(_densityOperation, densityEmits);
    setKnobEnabled(_densityEmissionScale, densityEmits);
    enableRemapKnobs(_densityFlame, densityEmits);
    enableControlKnobs(_densityControl, densityEmits);

    const bool temperatureEmits = flame && on(_emitTemperatureFromFlame);
    const KnobChoicePtr temperatureOperation = _temperatureOperation.lock();
    const bool pulls = temperatureOperation && (temperatureOperation->getValue() == (int)PyroTemperatureEmission::ePull);
    setKnobEnabled(_emitTemperatureFromFlame, flame);
    setKnobEnabled(_temperatureOperation, temperatureEmits);
    setKnobEnabled(_temperatureStrength, temperatureEmits && pulls);
    setKnobEnabled(_temperatureEmissionScale, temperatureEmits);
    enableRemapKnobs(_temperatureFlame, temperatureEmits);
    enableControlKnobs(_temperatureControl, temperatureEmits);

    const bool expands = flame && on(_addExpansion);
    setKnobEnabled(_flameLifespan, flame);
    setKnobEnabled(_addExpansion, flame);
    setKnobEnabled(_flameExpansionRate, expands);
    enableRemapKnobs(_expansionFlame, expands);
    enableControlKnobs(_expansionControl, expands);

    const bool divergenceScaled = on(_hourglassScaleByDivergence);
    setKnobEnabled(_hourglassUseRelativeDivergence, divergenceScaled);
    setKnobEnabled(_hourglassDivergenceScale, divergenceScaled);

    const bool colliders = on(_buildCollisionMask);
    const bool collisionLimited = colliders && on(_limitCollisionRange);
    const KnobChoicePtr collisionRangeType = _collisionRangeType.lock();
    const bool collisionStatic = collisionRangeType && (collisionRangeType->getValue() == (int)PyroSourceRangeType::eStaticFrame);
    setKnobEnabled(_limitCollisionRange, colliders);
    setKnobEnabled(_collisionRangeType, collisionLimited);
    setKnobEnabled(_collisionFrame, collisionLimited && collisionStatic);
    setKnobEnabled(_collisionFrameRange, collisionLimited && !collisionStatic);
    setKnobEnabled(_collisionCycleLength, collisionLimited && !collisionStatic);
    const KnobChoicePtr collisionTypeKnob = _collisionType.lock();
    const int collisionType = collisionTypeKnob ? collisionTypeKnob->getValue() : (int)PyroCollisionType::eGeometry;
    const bool namedGrids = collisionType == (int)PyroCollisionType::eSdfVolumeVelocity;
    setKnobEnabled(_collisionType, colliders);
    setKnobEnabled(_collisionVoxelSize, colliders && (collisionType == (int)PyroCollisionType::eGeometry));
    setKnobEnabled(_collisionOffset, colliders);
    setKnobEnabled(_collisionVelocityScale, colliders);
    setKnobEnabled(_collisionSdf, colliders && namedGrids);
    setKnobEnabled(_collisionVelocityVolume, colliders && namedGrids);
    setKnobEnabled(_collisionDeformingGeometry, colliders);
    setKnobEnabled(_usePointVelocityForCollisions, colliders && !namedGrids);
    setKnobEnabled(_useVolumeVelocityForCollisions, colliders);
    setKnobEnabled(_collideWithNonSdf, colliders);
    setKnobEnabled(_collisionBandwidth, on(_limitCollisionBandwidth));
    for (std::size_t a = 0; a < 3; ++a) {
        const KnobChoicePtr plane = _groundPlane[a].lock();
        setKnobEnabled(_groundPlanePosition[a], plane && (plane->getValue() != (int)PyroGroundPlaneMode::eOpen));
    }
    setKnobEnabled(_fieldsToCorrect, on(_correctCollisions));

    setKnobEnabled(_advectionMaxSteps, on(_advectionLimitSteps));
    setKnobEnabled(_advectionMaxBatchSize, on(_advectionLimitBatchSize));
    const bool ownVelocity = !on(_useFieldAdvectionSettingsForVelocity);
    setKnobEnabled(_velocityAdvection.scheme, ownVelocity);
    setKnobEnabled(_velocityAdvection.clampValues, ownVelocity);
    setKnobEnabled(_velocityAdvection.blend, ownVelocity);
    setKnobEnabled(_velocityAdvection.traceMethod, ownVelocity);
    setKnobEnabled(_velocityAdvection.cflCondition, ownVelocity);
} // PyroSolver::refreshEnabledKnobs

void
PyroSolver::enableRemapKnobs(const RemapKnobs& group,
                             bool enabled)
{
    const KnobBoolPtr remap = group.remap.lock();
    setKnobEnabled(group.range, enabled);
    setKnobEnabled(group.compute, enabled);
    setKnobEnabled(group.remap, enabled);
    setKnobEnabled(group.ramp, enabled && remap && remap->getValue());
}

void
PyroSolver::enableControlKnobs(const ControlKnobs& group,
                               bool outputOn)
{
    const KnobBoolPtr use = group.use.lock();
    const bool controlled = outputOn && use && use->getValue();
    setKnobEnabled(group.use, outputOn);
    setKnobEnabled(group.field, controlled);
    enableRemapKnobs(group.remap, controlled);
}

void
PyroSolver::refreshSourceKnobs(int block)
{
    const KnobChoicePtr operationKnob = _sources.getKnob<KnobChoice>(block, kPyroSolverSourceOperation);
    const KnobChoicePtr rankKnob = _sources.getKnob<KnobChoice>(block, kPyroSolverSourceRank);
    const PyroSourceOperation op = operationKnob ? (PyroSourceOperation)operationKnob->getValue() : PyroSourceOperation::eMaximum;
    const bool vector = rankKnob && (rankKnob->getValue() == (int)PyroSourceRank::eVector);
    const bool pull = op == PyroSourceOperation::ePull;
    const bool blend = op == PyroSourceOperation::eBlend;
    const auto enable = [&](const char* stem, bool enabled) {
        if (const KnobIPtr k = _sources.getKnob(block, stem)) {
            k->setAllDimensionsEnabled(enabled);
        }
    };
    enable(kPyroSolverSourceWeight, blend);
    enable(kPyroSolverSourceTargetWeight, blend);
    enable(kPyroSolverSourceAccelerationStrength, pull);
    enable(kPyroSolverSourceDecelerationStrength, pull);
    enable(kPyroSolverSourceDirectionStrength, pull && vector);
    enable(kPyroSolverSourceUseVectorLength, vector && ((op == PyroSourceOperation::eMaximum) || (op == PyroSourceOperation::eMinimum)));
    enable(kPyroSolverSourceAvoidNegatives, op == PyroSourceOperation::eSubtract);
}

void
PyroSolver::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    _sources.onKnobsAboutToBeLoaded(serialization);
    _exports.onKnobsAboutToBeLoaded(serialization);
}

void
PyroSolver::onKnobsLoaded()
{
    _sources.onKnobsLoaded();
    _exports.onKnobsLoaded();
    refreshEnabledKnobs();
    refreshCheckpointStatus();
}

// A new node loads no knobs, so its enabled states come from the defaults here.
void
PyroSolver::onEffectCreated(bool /*mayCreateFileDialog*/,
                            const CreateNodeArgs& /*args*/)
{
    refreshEnabledKnobs();
    refreshCheckpointStatus();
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
    if (_sources.onKnobChanged(k)) {
        refreshEnabledKnobs();

        return true;
    }
    if (_exports.onKnobChanged(k)) {
        return true;
    }
    if (const int block = _sources.blockOfKnob(k)) {
        refreshSourceKnobs(block);

        return false;
    }
    for (const RemapKnobs* group : { &_densityFlame, &_temperatureFlame }) {
        const KnobButtonPtr button = group->compute.lock();
        if (button && (k == button.get())) {
            computeFieldRange(kPyroFlameField, group->range, button);

            return true;
        }
    }
    for (const ControlKnobs* group : { &_densityControl, &_temperatureControl, &_expansionControl }) {
        const KnobButtonPtr button = group->remap.compute.lock();
        if (button && (k == button.get())) {
            const KnobStringPtr field = group->field.lock();
            const std::vector<std::string> names = pyroSplitNames(field ? field->getValue() : std::string());
            if (!names.empty()) {
                computeFieldRange(names.front(), group->remap.range, button);
            }

            return true;
        }
    }
    const KnobIPtr checkpointNaming[] = {
        _saveCheckpoints.lock(),
        _checkpointBaseName.lock(),
        _checkpointFolder.lock(),
        _checkpointVersion.lock(),
    };
    for (const KnobIPtr& knob : checkpointNaming) {
        if (knob && (k == knob.get())) {
            refreshCheckpointStatus();
        }
    }
    const KnobIPtr refreshing[] = {
        _simulationType.lock(),
        _limitSourceRange.lock(),
        _rangeType.lock(),
        _createFlameField.lock(),
        _emitDensityFromFlame.lock(),
        _densityFlame.remap.lock(),
        _densityControl.use.lock(),
        _densityControl.remap.remap.lock(),
        _emitTemperatureFromFlame.lock(),
        _temperatureOperation.lock(),
        _temperatureFlame.remap.lock(),
        _temperatureControl.use.lock(),
        _temperatureControl.remap.remap.lock(),
        _addExpansion.lock(),
        _expansionFlame.remap.lock(),
        _expansionControl.use.lock(),
        _expansionControl.remap.remap.lock(),
        _hourglassScaleByDivergence.lock(),
        _limitCollisionRange.lock(),
        _collisionRangeType.lock(),
        _collisionType.lock(),
        _groundPlane[0].lock(),
        _groundPlane[1].lock(),
        _groundPlane[2].lock(),
        _buildCollisionMask.lock(),
        _limitCollisionBandwidth.lock(),
        _correctCollisions.lock(),
        _advectionLimitSteps.lock(),
        _advectionLimitBatchSize.lock(),
        _useFieldAdvectionSettingsForVelocity.lock(),
        _saveCheckpoints.lock(),
    };
    for (const KnobIPtr& knob : refreshing) {
        if (knob && (k == knob.get())) {
            refreshEnabledKnobs();

            return true;
        }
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
    if (const KnobIntPtr k = _framesBeforeSolve.lock()) {
        s.framesBeforeSolve = std::max(0, k->getValue());
    }
    if (const KnobBoolPtr k = _saveCheckpoints.lock()) {
        s.checkpoints.save = k->getValue();
    }
    if (const KnobStringPtr k = _checkpointBaseName.lock()) {
        s.checkpoints.baseName = k->getValue();
    }
    if (const KnobPathPtr k = _checkpointFolder.lock()) {
        s.checkpoints.folder = k->getValue();
        const AppInstancePtr app = getApp();
        if (!s.checkpoints.folder.empty() && app && app->getProject()) {
            app->getProject()->canonicalizePath(s.checkpoints.folder);
        }
    }
    if (const KnobIntPtr k = _checkpointVersion.lock()) {
        s.checkpoints.version = std::max(0, k->getValue());
    }
    if (const KnobIntPtr k = _checkpointTrailLength.lock()) {
        s.checkpoints.trailLength = std::max(0, k->getValue());
    }
    if (const KnobIntPtr k = _checkpointInterval.lock()) {
        s.checkpoints.interval = std::max(1, k->getValue());
    }

    return s;
}

PyroSourceRange
PyroSolver::readSourceRange(double time) const
{
    const ViewSpec view = ViewSpec::current();
    PyroSourceRange r;
    const KnobChoicePtr type = _simulationType.lock();
    const bool minimal = type && (type->getValue() == ePyroSimulationMinimalGpu);
    r.limit = minimal || geoKnobValueAt<bool>(_limitSourceRange, r.limit, time, view);
    const int rangeType = geoKnobValueAt<int>(_rangeType, (int)r.type, time, view);
    r.type = (rangeType == (int)PyroSourceRangeType::eStaticFrame) ? PyroSourceRangeType::eStaticFrame : PyroSourceRangeType::eFrameRange;
    r.frame = geoKnobValueAt<int>(_frame, r.frame, time, view);
    r.first = geoKnobValueAt<int>(_sourceFrameRange, r.first, time, view, 0);
    r.last = geoKnobValueAt<int>(_sourceFrameRange, r.last, time, view, 1);
    r.cycleLength = geoKnobValueAt<int>(_cycleLength, r.cycleLength, time, view);

    return r;
}

std::vector<PyroSourceEntry>
PyroSolver::readSourceEntries(double time) const
{
    const ViewSpec view = ViewSpec::current();
    std::vector<PyroSourceEntry> entries;
    for (int block = 1; block <= _sources.getBlockCount(); ++block) {
        PyroSourceEntry e;
        e.activation = entryValue<KnobBool, bool>(_sources, block, kPyroSolverSourceActivation, e.activation, time, view);
        const int op = entryValue<KnobChoice, int>(_sources, block, kPyroSolverSourceOperation, (int)e.operation, time, view);
        e.operation = (PyroSourceOperation)std::clamp(op, 0, (int)PyroSourceOperation::eNone);
        const int rank = entryValue<KnobChoice, int>(_sources, block, kPyroSolverSourceRank, (int)e.rank, time, view);
        e.rank = (rank == (int)PyroSourceRank::eVector) ? PyroSourceRank::eVector : PyroSourceRank::eScalar;
        e.sourceVolume = entryValue<KnobString, std::string>(_sources, block, kPyroSolverSourceVolume, e.sourceVolume, time, view);
        e.targetField = entryValue<KnobString, std::string>(_sources, block, kPyroSolverSourceTargetField, e.targetField, time, view);
        const std::vector<std::string> targets = pyroSplitNames(e.targetField);
        e.targetField = targets.empty() ? std::string() : targets.front();
        e.sourceWeight = entryValue<KnobString, std::string>(_sources, block, kPyroSolverSourceWeight, e.sourceWeight, time, view);
        e.targetWeight = entryValue<KnobString, std::string>(_sources, block, kPyroSolverSourceTargetWeight, e.targetWeight, time, view);
        e.sourceScale = entryValue<KnobDouble, double>(_sources, block, kPyroSolverSourceScale, e.sourceScale, time, view);
        e.useTimestep = entryValue<KnobBool, bool>(_sources, block, kPyroSolverSourceUseTimestep, e.useTimestep, time, view);
        e.accelerationStrength = entryValue<KnobDouble, double>(_sources, block, kPyroSolverSourceAccelerationStrength, e.accelerationStrength, time, view);
        e.decelerationStrength = entryValue<KnobDouble, double>(_sources, block, kPyroSolverSourceDecelerationStrength, e.decelerationStrength, time, view);
        e.directionStrength = entryValue<KnobDouble, double>(_sources, block, kPyroSolverSourceDirectionStrength, e.directionStrength, time, view);
        e.useVectorLength = entryValue<KnobBool, bool>(_sources, block, kPyroSolverSourceUseVectorLength, e.useVectorLength, time, view);
        e.avoidNegatives = entryValue<KnobBool, bool>(_sources, block, kPyroSolverSourceAvoidNegatives, e.avoidNegatives, time, view);
        entries.push_back(e);
    }

    return entries;
} // PyroSolver::readSourceEntries

PyroRemapSettings
PyroSolver::readRemap(const RemapKnobs& group,
                      double time) const
{
    const ViewSpec view = ViewSpec::current();
    PyroRemapSettings r;
    r.range[0] = geoKnobValueAt<double>(group.range, r.range[0], time, view, 0);
    r.range[1] = geoKnobValueAt<double>(group.range, r.range[1], time, view, 1);
    r.remap = geoKnobValueAt<bool>(group.remap, r.remap, time, view);
    if (const KnobParametricPtr ramp = group.ramp.lock()) {
        const CurveSnapshot curve(ramp->getParametricCurve(0));
        r.ramp.resize(kPyroControlRampSamples);
        for (int i = 0; i < kPyroControlRampSamples; ++i) {
            r.ramp[static_cast<std::size_t>(i)] = (float)curve.valueAt((double)i / (double)(kPyroControlRampSamples - 1));
        }
    }

    return r;
}

PyroControlSettings
PyroSolver::readControl(const ControlKnobs& group,
                        double time) const
{
    const ViewSpec view = ViewSpec::current();
    PyroControlSettings c;
    c.use = geoKnobValueAt<bool>(group.use, c.use, time, view);
    const std::vector<std::string> names = pyroSplitNames(geoKnobValueAt<std::string>(group.field, c.field, time, view));
    // An empty field names no field, which leaves the output at full strength.
    c.field = names.empty() ? std::string() : names.front();
    c.remap = readRemap(group.remap, time);

    return c;
}

PyroCombustionPassSettings
PyroSolver::readCombustionSettings(double time) const
{
    const ViewSpec view = ViewSpec::current();
    PyroCombustionPassSettings c;
    // Emission and expansion come from the flame alone: without it there is nothing to burn, only
    // a host round trip per substep.
    const bool flame = geoKnobValueAt<bool>(_createFlameField, c.flame.createFlame, time, view);
    c.flame.createFlame = flame;
    c.flame.flameLifespan = geoKnobValueAt<double>(_flameLifespan, c.flame.flameLifespan, time, view);
    c.flame.addExpansion = flame && geoKnobValueAt<bool>(_addExpansion, c.flame.addExpansion, time, view);
    c.flame.expansionRate = geoKnobValueAt<double>(_flameExpansionRate, c.flame.expansionRate, time, view);
    c.flame.expansionFlame = readRemap(_expansionFlame, time);
    c.flame.expansionControl = readControl(_expansionControl, time);

    c.emitDensity = flame && geoKnobValueAt<bool>(_emitDensityFromFlame, c.emitDensity, time, view);
    const int densityOperation = geoKnobValueAt<int>(_densityOperation, (int)c.densityOperation, time, view);
    c.densityOperation = (PyroDensityEmission)std::clamp(densityOperation, 0, (int)PyroDensityEmission::eAdd);
    c.densityScale = geoKnobValueAt<double>(_densityEmissionScale, c.densityScale, time, view);
    c.densityFlame = readRemap(_densityFlame, time);
    c.densityControl = readControl(_densityControl, time);

    c.emitTemperature = flame && geoKnobValueAt<bool>(_emitTemperatureFromFlame, c.emitTemperature, time, view);
    const int temperatureOperation = geoKnobValueAt<int>(_temperatureOperation, (int)c.temperatureOperation, time, view);
    c.temperatureOperation = (PyroTemperatureEmission)std::clamp(temperatureOperation, 0, (int)PyroTemperatureEmission::eAdd);
    c.temperatureStrength = geoKnobValueAt<double>(_temperatureStrength, c.temperatureStrength, time, view);
    c.temperatureScale = geoKnobValueAt<double>(_temperatureEmissionScale, c.temperatureScale, time, view);
    c.temperatureFlame = readRemap(_temperatureFlame, time);
    c.temperatureControl = readControl(_temperatureControl, time);

    return c;
}

PyroHourglassSettings
PyroSolver::readHourglassSettings(double time) const
{
    const ViewSpec view = ViewSpec::current();
    PyroHourglassSettings h;
    h.amount = std::clamp(geoKnobValueAt<double>(_hourglassAmount, h.amount, time, view), 0., 1.);
    h.scaleByDivergence = geoKnobValueAt<bool>(_hourglassScaleByDivergence, h.scaleByDivergence, time, view);
    h.relativeDivergence = geoKnobValueAt<bool>(_hourglassUseRelativeDivergence, h.relativeDivergence, time, view);
    h.divergenceScale = std::max(0., geoKnobValueAt<double>(_hourglassDivergenceScale, h.divergenceScale, time, view));

    return h;
}

PyroSolver::CollisionSettings
PyroSolver::readCollisionSettings(double time) const
{
    const ViewSpec view = ViewSpec::current();
    CollisionSettings c;
    PyroSourceRange& r = c.range;
    r.limit = geoKnobValueAt<bool>(_limitCollisionRange, r.limit, time, view);
    const int rangeType = geoKnobValueAt<int>(_collisionRangeType, (int)r.type, time, view);
    r.type = (rangeType == (int)PyroSourceRangeType::eStaticFrame) ? PyroSourceRangeType::eStaticFrame : PyroSourceRangeType::eFrameRange;
    r.frame = geoKnobValueAt<int>(_collisionFrame, r.frame, time, view);
    r.first = geoKnobValueAt<int>(_collisionFrameRange, r.first, time, view, 0);
    r.last = geoKnobValueAt<int>(_collisionFrameRange, r.last, time, view, 1);
    r.cycleLength = geoKnobValueAt<int>(_collisionCycleLength, r.cycleLength, time, view);

    c.buildMask = geoKnobValueAt<bool>(_buildCollisionMask, c.buildMask, time, view);
    PyroCollisionSettings& k = c.collider;
    const int type = geoKnobValueAt<int>(_collisionType, (int)k.type, time, view);
    k.type = (PyroCollisionType)std::clamp(type, 0, (int)PyroCollisionType::eSdfVolumeVelocity);
    const double voxelSize = geoKnobValueAt<double>(_collisionVoxelSize, 0., time, view);
    k.voxelSize = (voxelSize > 0.) ? voxelSize : readSettings().voxelSize;
    k.offset = geoKnobValueAt<double>(_collisionOffset, k.offset, time, view);
    k.velocityScale = geoKnobValueAt<double>(_collisionVelocityScale, k.velocityScale, time, view);
    k.sdfName = geoKnobValueAt<std::string>(_collisionSdf, k.sdfName, time, view);
    k.velocityName = geoKnobValueAt<std::string>(_collisionVelocityVolume, k.velocityName, time, view);
    k.useDeformingGeometry = geoKnobValueAt<bool>(_collisionDeformingGeometry, k.useDeformingGeometry, time, view);
    k.limitBandwidth = geoKnobValueAt<bool>(_limitCollisionBandwidth, k.limitBandwidth, time, view);
    k.bandwidth = geoKnobValueAt<double>(_collisionBandwidth, k.bandwidth, time, view);
    k.usePointVelocity = geoKnobValueAt<bool>(_usePointVelocityForCollisions, k.usePointVelocity, time, view);
    k.useVolumeVelocity = geoKnobValueAt<bool>(_useVolumeVelocityForCollisions, k.useVolumeVelocity, time, view);
    k.collideWithNonSdf = geoKnobValueAt<bool>(_collideWithNonSdf, k.collideWithNonSdf, time, view);

    for (std::size_t a = 0; a < 3; ++a) {
        const int mode = geoKnobValueAt<int>(_groundPlane[a], (int)PyroGroundPlaneMode::eOpen, time, view);
        c.groundPlanes[a].mode = (PyroGroundPlaneMode)std::clamp(mode, 0, (int)PyroGroundPlaneMode::eClosedAbove);
        c.groundPlanes[a].coordinate = geoKnobValueAt<double>(_groundPlanePosition[a], 0., time, view);
    }

    c.correctCollisions = geoKnobValueAt<bool>(_correctCollisions, c.correctCollisions, time, view);
    c.correctFields = pyroSplitNames(geoKnobValueAt<std::string>(_fieldsToCorrect, std::string(), time, view));

    return c;
} // PyroSolver::readCollisionSettings

PyroAdvectSchemeSettings
PyroSolver::readAdvectScheme(const AdvectSchemeKnobs& knobs,
                             const PyroAdvectSchemeSettings& fallback,
                             double time) const
{
    const ViewSpec view = ViewSpec::current();
    PyroAdvectSchemeSettings a = fallback;
    a.scheme = (PyroAdvectionScheme)std::clamp(geoKnobValueAt<int>(knobs.scheme, (int)a.scheme, time, view), 0, (int)PyroAdvectionScheme::eBFECC);
    a.clampValues = (PyroAdvectClamp)std::clamp(geoKnobValueAt<int>(knobs.clampValues, (int)a.clampValues, time, view), 0, (int)PyroAdvectClamp::eRevert);
    a.blend = geoKnobValueAt<double>(knobs.blend, a.blend, time, view);
    a.traceMethod = (PyroTraceMethod)std::clamp(geoKnobValueAt<int>(knobs.traceMethod, (int)a.traceMethod, time, view), 0,
                                                (int)PyroTraceMethod::eTraceRungeKutta4);
    a.cflCondition = geoKnobValueAt<double>(knobs.cflCondition, a.cflCondition, time, view);

    return a;
}

PyroAdvectSettings
PyroSolver::readAdvectSettings(double time) const
{
    const ViewSpec view = ViewSpec::current();
    PyroAdvectSettings a;
    a.fields = readAdvectScheme(_fieldAdvection, a.fields, time);
    a.velocityUsesFieldSettings = geoKnobValueAt<bool>(_useFieldAdvectionSettingsForVelocity, a.velocityUsesFieldSettings, time, view);
    a.velocity = readAdvectScheme(_velocityAdvection, a.velocity, time);
    a.limitSteps = geoKnobValueAt<bool>(_advectionLimitSteps, a.limitSteps, time, view);
    a.maxSteps = geoKnobValueAt<int>(_advectionMaxSteps, a.maxSteps, time, view);
    a.limitBatchSize = geoKnobValueAt<bool>(_advectionLimitBatchSize, a.limitBatchSize, time, view);
    a.maxBatchSize = geoKnobValueAt<int>(_advectionMaxBatchSize, a.maxBatchSize, time, view);
    a.extraFields = pyroSplitNames(geoKnobValueAt<std::string>(_advectionExtraFields, std::string(), time, view));

    return a;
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
    p.advect = readAdvectSettings(time);
    const int reflection = geoKnobValueAt<int>(_advectionReflection, (int)p.project.reflection, time, view);
    p.project.reflection = (PyroAdvectionReflection)std::clamp(reflection, 0, (int)PyroAdvectionReflection::eDoubleProject);
    p.project.reflectionAmount = geoKnobValueAt<double>(_reflectionAmount, p.project.reflectionAmount, time, view);
    p.quantizeToMaxSubsteps = geoKnobValueAt<bool>(_quantizeToMaxSubsteps, p.quantizeToMaxSubsteps, time, view);
    if (geoKnobValueAt<bool>(_singleVCycleForPressureProjection, false, time, view)) {
        p.project.pressure.method = PyroSolveMethod::eSingleVCycle;
    }
    p.project.viscosity.viscosity = geoKnobValueAt<double>(_viscosity, p.project.viscosity.viscosity, time, view);
    p.project.hourglass = readHourglassSettings(time);
    p.calculateSpeed = geoKnobValueAt<bool>(_calculateSpeedField, p.calculateSpeed, time, view);
    if (geoKnobValueAt<bool>(_visualizeFilterStrength, false, time, view)) {
        p.filterStrengthField = kPyroFilterStrengthField;
    }
    p.combustion = readCombustionSettings(time);
    const CollisionSettings collision = readCollisionSettings(time);
    p.collision = collision.collider;
    p.groundPlanes = collision.groundPlanes;
    p.correctCollisions = collision.correctCollisions;
    p.correctFields = collision.correctFields;

    SparseTileResizeSettings& b = p.bounds;
    b.limitMaximumSize = geoKnobValueAt<bool>(_limitMaximumSize, b.limitMaximumSize, time, view);
    for (int d = 0; d < 3; ++d) {
        b.size[static_cast<std::size_t>(d)] = geoKnobValueAt<double>(_size, b.size[static_cast<std::size_t>(d)], time, view, d);
        b.center[static_cast<std::size_t>(d)] = geoKnobValueAt<double>(_center, b.center[static_cast<std::size_t>(d)], time, view, d);
    }
    b.padding = geoKnobValueAt<double>(_padding, b.padding, time, view);
    b.referenceFields = pyroSplitNames(geoKnobValueAt<std::string>(_referenceFields, std::string(), time, view));
    if (!p.combustion.flame.createFlame) {
        // The simulation then holds no flame field, and the resize rejects a field it lacks.
        b.referenceFields.erase(std::remove(b.referenceFields.begin(), b.referenceFields.end(), std::string(kPyroFlameField)), b.referenceFields.end());
    }
    b.referenceThreshold = (float)geoKnobValueAt<double>(_referenceThreshold, b.referenceThreshold, time, view);
    b.extraFields = pyroSplitNames(geoKnobValueAt<std::string>(_extraFields, std::string(), time, view));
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
    if (simulationType == ePyroSimulationSparse) {
        const int rule = geoKnobValueAt<int>(_resetRule, (int)p.resetRule, time, view);
        p.resetRule = (PyroResetRule)std::clamp(rule, 0, (int)PyroResetRule::eNewlyOccupiedOrDeoccupied);
        p.resetFields = pyroSplitNames(geoKnobValueAt<std::string>(_fieldsToReset, std::string(), time, view));
    } else {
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

std::vector<PyroExportField>
PyroSolver::readExportFields(double time) const
{
    const ViewSpec view = ViewSpec::current();
    std::vector<PyroExportField> fields;
    std::unordered_set<std::string> seen;
    for (int block = 1; block <= _exports.getBlockCount(); ++block) {
        if (!entryValue<KnobBool, bool>(_exports, block, kPyroSolverExportEnabled, true, time, view)) {
            continue;
        }
        const std::vector<std::string> names = pyroSplitNames(entryValue<KnobString, std::string>(_exports, block, kPyroSolverExportField, std::string(), time, view));
        if (names.empty() || !seen.insert(names.front()).second) {
            continue;
        }
        PyroExportField f;
        f.field = names.front();
        const int visualization = entryValue<KnobChoice, int>(_exports, block, kPyroSolverExportVisualization, (int)f.visualization, time, view);
        f.visualization = (visualization == (int)ePyroExportVisualizationInvisible) ? ePyroExportVisualizationInvisible : ePyroExportVisualizationSmoke;
        fields.push_back(f);
    }

    return fields;
}

GeoDetailConstPtr
PyroSolver::exportOutput(const GeoDetailConstPtr& solved,
                         int frame,
                         const std::vector<std::string>& guides,
                         std::string* note) const
{
    note->clear();
    if (!solved) {
        return solved;
    }
    std::map<std::string, GeoOffset> byName;
    solved->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (solved->primitiveType(prim) == eGeoPrimitiveVDB) {
            (void)byName.emplace(std::string(geoVDBName(*solved, prim)), prim);
        }
    });

    GeoDetailBuilder builder;
    std::string missing;
    std::unordered_set<std::string> exported;
    const auto append = [&](GeoOffset prim, const GeoVDBGridConstPtr& grid, const std::string& name) {
        const std::array<double, 3> position = solved->pointPosition(solved->vertexPoint(solved->primitiveVertices(prim).start));
        const GeoOffset point = builder.appendPoints(1);
        builder.setPointPosition(point, position[0], position[1], position[2]);
        (void)geoAppendVDB(builder, point, grid, name);
        (void)exported.insert(name);
    };
    for (const PyroExportField& f : readExportFields((double)frame)) {
        const auto found = byName.find(f.field);
        if (found == byName.end()) {
            missing += (missing.empty() ? "" : ", ") + f.field;
            continue;
        }
        const GeoOffset prim = found->second;
        const GeoVDBGridConstPtr& wrapped = geoVDB(*solved, prim);
        const GeoVDBGridBaseConstPtr& grid = wrapped->grid();
        GeoVDBGridConstPtr shown = wrapped;
        const bool hide = (f.visualization == ePyroExportVisualizationInvisible) && grid->isType<openvdb::FloatGrid>();
        if (hide && (grid->getGridClass() != openvdb::GRID_UNKNOWN)) {
            // The metadata is copied whole and the tree shared, so only the class changes.
            openvdb::MetaMap meta(static_cast<const openvdb::MetaMap&>(*grid));
            meta.removeMeta(openvdb::GridBase::META_GRID_CLASS);
            meta.insertMeta(openvdb::GridBase::META_GRID_CLASS, openvdb::StringMetadata(openvdb::GridBase::gridClassToString(openvdb::GRID_UNKNOWN)));
            shown = wrapped->withGrid(grid->copyGridReplacingMetadata(meta));
        }
        append(prim, shown, f.field);
    }
    // A guide exists only to be looked at, so it is output whatever Export Fields lists.
    for (const std::string& guide : guides) {
        const auto found = byName.find(guide);
        if ((found != byName.end()) && (exported.find(guide) == exported.end())) {
            append(found->second, geoVDB(*solved, found->second), guide);
        }
    }
    if (!missing.empty()) {
        *note = getScriptName_mt_safe() + ": " + tr("the simulation has no field named %1 to export at frame %2.").arg(QString::fromUtf8(missing.c_str())).arg(frame).toStdString();
    }

    return std::make_shared<const GeoDetail>(builder.finish());
}

std::vector<std::string>
PyroSolver::guideFieldsAt(int frame,
                          ViewIdx view) const
{
    std::vector<std::string> guides;
    const auto addGuide = [&guides](const std::string& guide) {
        if (!guide.empty() && (std::find(guides.begin(), guides.end(), guide) == guides.end())) {
            guides.push_back(guide);
        }
    };
    if (geoKnobValueAt<bool>(_visualizeFilterStrength, false, (double)frame, ViewSpec::current())) {
        addGuide(kPyroFilterStrengthField);
    }
    const NodePtr node = getNode();
    std::vector<PyroChainedMicrosolver> chain;
    std::string chainError;
    if (!node || !pyroCollectMicrosolvers(node->getInput(kForcesInput), (double)frame, &chain, &chainError)) {
        return guides;
    }
    for (const PyroChainedMicrosolver& chained : chain) {
        addGuide(chained.effect->guideFieldAt((double)frame, view));
    }

    return guides;
}

StatusEnum
PyroSolver::outputFrame(const GeoDetailConstPtr& solved,
                        int frame,
                        ViewIdx view,
                        const FrameNotes& notes,
                        GeoDetailConstPtr* outputDetail)
{
    std::string missing;
    *outputDetail = exportOutput(solved, frame, guideFieldsAt(frame, view), &missing);
    if (!*outputDetail) {
        *outputDetail = std::make_shared<const GeoDetail>();
    }
    std::vector<std::string> all = notes.notes;
    if (!missing.empty()) {
        all.push_back(missing);
    }
    postMessage(notes.warning ? eMessageTypeWarning : eMessageTypeInfo, geoJoinNotes(all));

    return eStatusOK;
}

void
PyroSolver::rememberNotes(const GeoSimSeries& series,
                          int frame,
                          const FrameNotes& notes)
{
    std::lock_guard<std::mutex> lock(_frameNotesMutex);
    if (notes.notes.empty()) {
        const auto found = _frameNotes.find(series);
        if (found != _frameNotes.end()) {
            found->second.erase(frame);
        }
    } else {
        _frameNotes[series][frame] = notes;
    }
}

PyroSolver::FrameNotes
PyroSolver::notesOf(const GeoSimSeries& series,
                    int frame) const
{
    std::lock_guard<std::mutex> lock(_frameNotesMutex);
    const auto found = _frameNotes.find(series);
    if (found == _frameNotes.end()) {
        return FrameNotes();
    }
    const auto notes = found->second.find(frame);

    return (notes != found->second.end()) ? notes->second : FrameNotes();
}

void
PyroSolver::forgetNotesExcept(U64 hash)
{
    std::lock_guard<std::mutex> lock(_frameNotesMutex);
    std::erase_if(_frameNotes, [hash](const auto& entry) { return entry.first.hash != hash; });
}

void
PyroSolver::resetSimulation()
{
    std::unique_ptr<Resident> stale;
    {
        std::lock_guard<std::mutex> commit(_commitMutex);
        {
            std::lock_guard<std::mutex> lock(_residentMutex);
            stale = std::move(_resident);
            _resetFromHash = _nodeHash;
            _resetFromHashKnown = _nodeHashKnown;
        }
        ++_resetGeneration;
        _simCache->clear();
    }
    stale.reset();
    forgetResumed();
    const KnobIntPtr epoch = _simulationEpoch.lock();
    if (epoch) {
        (void)epoch->setValue(epoch->getValue() + 1);
    }
    GeoSolverWalks::notifyKeptFramesChanged(0);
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

void
PyroSolver::forgetSolvedFrames()
{
    std::unique_ptr<Resident> stale;
    {
        std::lock_guard<std::mutex> commit(_commitMutex);
        {
            std::lock_guard<std::mutex> lock(_residentMutex);
            stale = std::move(_resident);
        }
        _simCache->clear();
    }
    if (stale) {
        dropPartialFrame(*stale);
    }
    stale.reset();
    forgetResumed();
    GeoSolverWalks::notifyKeptFramesChanged(0);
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

std::uint64_t
PyroSolver::getSideInputConversionCount() const
{
    return _sideInputConversions.load();
}

const GeoSimCache&
PyroSolver::getSimCache() const
{
    return *_simCache;
}

std::map<int, bool>
PyroSolver::getKeptFrames() const
{
    GeoSimSeries series;
    {
        std::lock_guard<std::mutex> lock(_outputMutex);
        if (!_hasOutput) {
            return std::map<int, bool>();
        }
        series = _outputSeries;
    }

    return _simCache->frames(series);
}

bool
PyroSolver::outputKeptFrame(int frame) const
{
    GeoSimSeries series;
    {
        std::lock_guard<std::mutex> lock(_outputMutex);
        if (!_hasOutput) {
            return false;
        }
        if (_outputFrame != frame) {
            _outputShownAway = true;
        } else if (_outputKept || !_outputShownAway) {
            return _outputKept;
        }
        series = _outputSeries;
    }
    // Shown again from the geometry cache without asking this node: kept, as it was solved before.
    const std::map<int, bool> kept = _simCache->frames(series);

    return kept.count(frame) > 0;
}

bool
PyroSolver::commitOutput(const GeoSimSeries& series,
                         std::uint64_t resetGeneration,
                         int frame,
                         bool kept,
                         const GeoDetailConstPtr& solved,
                         bool retainOnlySolved)
{
    std::lock_guard<std::mutex> commit(_commitMutex);
    if (_resetGeneration.load() != resetGeneration) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(_residentMutex);
        // An edit not yet hashed is left to onNodeHashChanged, which drops what this commits.
        const bool edited = _nodeHashKnown && (_nodeHash != series.hash);
        const bool reset = _resetFromHashKnown && (_resetFromHash == series.hash);
        if (edited || reset) {
            return false;
        }
    }
    if (solved) {
        _simCache->insert(series, frame, solved);
        if (retainOnlySolved) {
            _simCache->retainOnly(series, frame);
        }
    }
    std::lock_guard<std::mutex> lock(_outputMutex);

    _outputSeries = series;
    _outputFrame = frame;
    _outputKept = kept;
    _outputShownAway = false;
    _hasOutput = true;

    return true;
}

bool
PyroSolver::getResidentFrame(int* frame) const
{
    std::lock_guard<std::mutex> lock(_residentMutex);
    if (!_resident) {
        return false;
    }
    if (frame) {
        *frame = _resident->frame;
    }

    return true;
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
    return (inputNb == 0) || (inputNb == 1) || (inputNb == kForcesInput);
}

bool
PyroSolver::refusesInputNode(int inputNb,
                             const Node& upstream,
                             std::string* reason) const
{
    return (inputNb == kForcesInput) && pyroRefusesMicrosolverChainInput(upstream, reason);
}

void
PyroSolver::appendNodeContentHash(ContentHasher& h) const
{
    // Every step's length follows the project's frame rate, which is no knob of this node.
    const AppInstancePtr app = getApp();
    h.appendDouble(app ? app->getProjectFrameRate() : 24.);
}

U64
PyroSolver::solveHash() const
{
    std::vector<std::pair<std::string, U64>> entries;
    bool anyExpression = false;
    const KnobsVec knobs = getKnobs_mt_safe();
    for (const KnobIPtr& knob : knobs) {
        if (!knob || !knob->isRenderHashed() || !knob->getHashNamespace().empty()) {
            continue;
        }
        // Export Fields only picks which solved fields reach the output, after the solve. Matched by
        // name: a hash taken while an export block is created or deleted would otherwise fold in its
        // knobs and drop every solved frame.
        if (_exports.ownsKnobName(knob->getName())) {
            continue;
        }
        bool hasExpression = false;
        bool readsOutsideKnob = false;
        knob->getContentHashDependencies(&hasExpression, &readsOutsideKnob);
        anyExpression = anyExpression || hasExpression;
        // Computed live, it folds in the hashes of whatever the knob's expression, link or read
        // source depends on, so a simulation knob driven by an Export Fields knob still re-solves.
        entries.push_back(std::make_pair(knob->getName(), knob->getContentHash()));
    }
    std::sort(entries.begin(), entries.end());
    ContentHasher h;
    h.appendString(std::string("PyroSolver solve"));
    h.appendString(getPluginID());
    h.appendU64(entries.size());
    for (const std::pair<std::string, U64>& entry : entries) {
        h.appendString(entry.first);
        h.appendU64(entry.second);
    }
    appendNodeContentHash(h);
    const NodePtr node = getNode();
    const int inputCount = node ? node->getNInputs() : 0;
    for (int i = 0; i < inputCount; ++i) {
        const NodePtr input = node->getInput(i);
        h.appendBool(bool(input));
        if (input) {
            h.appendU64(input->getStoredBaseContentHash());
        }
    }
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    h.appendU64(project ? project->getContentDigest() : 0);
    // As in the render hash: expressions resolve nodes by name relative to this one and may read
    // the project's frame range, which the project digest leaves out.
    h.appendBool(anyExpression);
    if (anyExpression) {
        h.appendString(node ? node->getFullyQualifiedName() : std::string());
        double first = 0., last = 0.;
        if (project) {
            project->getFrameRange(&first, &last);
        }
        h.appendDouble(first);
        h.appendDouble(last);
    }

    return h.finalize();
}

void
PyroSolver::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);

    _cooks.onHashChanged(hash);
    const U64 solve = solveHash();
    bool solveChanged = false;
    std::unique_ptr<Resident> stale;
    {
        std::lock_guard<std::mutex> commit(_commitMutex);
        {
            std::lock_guard<std::mutex> lock(_residentMutex);
            solveChanged = !_nodeHashKnown || (_nodeHash != solve);
            _nodeHash = solve;
            _nodeHashKnown = true;
            if (_resident && (_resident->series.hash != solve)) {
                stale = std::move(_resident);
            }
        }
        _simCache->retainHash(solve);
    }
    stale.reset();
    // An Export Fields edit changes the output but keeps every solved frame.
    if (solveChanged) {
        GeoSolverWalks::notifyKeptFramesChanged(0);
        queueCheckpointStatusRefresh();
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

void
PyroSolver::refreshCheckpointStatus()
{
    _checkpointStatusQueued.store(false);
    const KnobStringPtr status = _checkpointStatus.lock();
    if (!status) {
        return;
    }
    PyroCheckpointWritten last;
    {
        std::lock_guard<std::mutex> lock(_checkpointStatusMutex);
        last = _lastCheckpoint;
    }
    const PyroCheckpointSettings settings = readSettings().checkpoints;
    const U64 identity = currentCheckpointIdentity();
    if (!QCoreApplication::instance()) {
        const std::string text = pyroCheckpointStatus(settings, last, identity);
        if (status->getValue() != text) {
            (void)status->setValue(text);
        }

        return;
    }
    const std::shared_ptr<std::atomic<bool>> job = startBackgroundJob(status.get());
    const EffectInstanceWPtr weakSelf = shared_from_this();
    const KnobI* key = status.get();
    // Each file is opened to read its stamps, which can take a while on a slow or remote folder.
    QThreadPool::globalInstance()->start([weakSelf, key, job, settings, last, identity]() {
        const std::string text = pyroCheckpointStatus(settings, last, identity, [job]() {
            return job->load();
        });
        if (job->load() || !QCoreApplication::instance()) {
            return;
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [weakSelf, key, job, text]() {
            const EffectInstancePtr self = weakSelf.lock();
            PyroSolver* solver = dynamic_cast<PyroSolver*>(self.get());
            if (!solver || job->load() || !solver->endBackgroundJob(key, job)) {
                return;
            }
            const KnobStringPtr knob = solver->_checkpointStatus.lock();
            if (knob && (knob->getValue() != text)) {
                (void)knob->setValue(text);
            } }, Qt::QueuedConnection);
    });
}

void
PyroSolver::noteCheckpointWritten(int frame,
                                  const std::string& path)
{
    {
        std::lock_guard<std::mutex> lock(_checkpointStatusMutex);
        _lastCheckpoint.written = true;
        _lastCheckpoint.frame = frame;
        _lastCheckpoint.path = path;
    }
    queueCheckpointStatusRefresh();
}

void
PyroSolver::queueCheckpointStatusRefresh()
{
    QCoreApplication* app = QCoreApplication::instance();
    // A hash change can reach a solver no shared pointer owns yet, or any longer.
    const EffectInstanceWPtr weakSelf = weak_from_this();
    if (!app || weakSelf.expired()) {
        return;
    }
    // Queued even from the main thread, so no knob is set in the middle of a solve.
    if (_checkpointStatusQueued.exchange(true)) {
        return;
    }
    QMetaObject::invokeMethod(app, [weakSelf]() {
            const EffectInstancePtr self = weakSelf.lock();
            if (PyroSolver* solver = dynamic_cast<PyroSolver*>(self.get())) {
                solver->refreshCheckpointStatus();
            } }, Qt::QueuedConnection);
}

U64
PyroSolver::currentCheckpointIdentity() const
{
    const U64 hash = solveHash();
    std::lock_guard<std::mutex> lock(_outputMutex);
    if (_hasOutput && (_outputSeries.hash == hash)) {
        return pyroCheckpointIdentity(hash, _outputSeries.contextKey, _outputSeries.view);
    }

    return pyroCheckpointIdentity(hash, _renderedContextKey, _renderedView);
}

void
PyroSolver::noteResumed(const GeoSimSeries& series,
                        int frame)
{
    std::lock_guard<std::mutex> lock(_outputMutex);
    _resumeSeries = series;
    _resumeFrame = frame;
    _hasResume = true;
}

void
PyroSolver::forgetResumed()
{
    std::lock_guard<std::mutex> lock(_outputMutex);
    _hasResume = false;
}

bool
PyroSolver::getResumedFrame(int* frame) const
{
    std::lock_guard<std::mutex> lock(_outputMutex);
    if (!_hasResume || !_hasOutput || !(_outputSeries == _resumeSeries)) {
        return false;
    }
    if (frame) {
        *frame = _resumeFrame;
    }

    return true;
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
PyroSolver::readVolumes(const GeoRenderActionArgs& args,
                        int frame,
                        bool instances,
                        std::vector<PyroSourceVolume>* volumes,
                        std::string* errorMessage)
{
    volumes->clear();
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
    std::vector<PyroSourceVolume> grids;
    std::unordered_set<GeoOffset> usedPoints;
    detail->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail->primitiveType(prim) != eGeoPrimitiveVDB) {
            return;
        }
        const GeoVDBGridBaseConstPtr& grid = geoVDBGrid(*detail, prim);
        if (grid) {
            grids.push_back({ std::string(geoVDBName(*detail, prim)), grid });
        }
        const GeoVertexRange range = detail->primitiveVertices(prim);
        for (GeoOffset v = 0; v < range.count; ++v) {
            usedPoints.insert(detail->vertexPoint(range.start + v));
        }
    });
    if (!instances) {
        *volumes = std::move(grids);

        return eStatusOK;
    }

    const auto numeric = [&detail](const char* name, int tuple) -> const GeoAttribute* {
        const GeoAttribute* a = detail->findAttribute(eGeoAttribClassPoint, name);

        return (a && geoIsNumeric(*a) && (a->tupleSize() >= tuple)) ? a : nullptr;
    };
    const GeoAttribute* orient = numeric("orient", 4);
    const GeoAttribute* pivot = numeric("pivot", 3);
    std::vector<double> buffer;
    const auto read = [&buffer](const GeoAttribute* a, GeoOffset point) {
        buffer.resize((std::size_t)a->tupleSize());
        geoReadNumeric(*a, (std::size_t)point, std::span<double>(buffer.data(), buffer.size()));
    };
    detail->pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        if (usedPoints.count(point)) {
            return;
        }
        const std::array<double, 3> position = detail->pointPosition(point);
        std::array<double, 4> rotation = { 0., 0., 0., 1. };
        std::array<double, 3> about = { 0., 0., 0. };
        if (orient) {
            read(orient, point);
            rotation = { buffer[0], buffer[1], buffer[2], buffer[3] };
        }
        if (pivot) {
            read(pivot, point);
            about = { buffer[0], buffer[1], buffer[2] };
        }
        for (const PyroSourceVolume& g : grids) {
            volumes->push_back({ g.name, pyroInstanceGrid(g.grid, position, rotation, about) });
        }
    });

    return eStatusOK;
} // PyroSolver::readVolumes

StatusEnum
PyroSolver::readCollisionInput(const GeoRenderActionArgs& args,
                               int frame,
                               GeoDetailConstPtr* detail,
                               std::string* errorMessage)
{
    detail->reset();
    const EffectInstancePtr input = getInput(1);
    if (!input || !input->producesGeometryData()) {
        return eStatusOK;
    }
    std::string inputError;
    const RenderRoIRetCode code = input->evaluateGeometry(EvaluateGeometryArgs((double)frame, args.view, args.byPassCache, getCurrentRenderContext()),
                                                          detail, &inputError);
    if (code != eRenderRoIRetCodeOk) {
        detail->reset();
        if ((code == eRenderRoIRetCodeAborted) || aborted()) {
            return eStatusFailed;
        }

        return fail(tr("Volumes Or Geometry For Collision failed at frame %1: %2").arg(frame).arg(QString::fromUtf8(inputError.c_str())).toStdString(),
                    errorMessage);
    }

    return eStatusOK;
} // PyroSolver::readCollisionInput

void
PyroSolver::computeFieldRange(const std::string& fieldName,
                              const KnobDoubleWPtr& rangeKnob,
                              const KnobButtonPtr& button)
{
    if (!button) {
        return;
    }
    const std::string missing = getScriptName_mt_safe() + ": " + tr("%1 found no solved %2 field with active tiles in memory, so the range is kept: solve a frame first, or wait for the solve running to finish.").arg(QString::fromUtf8(button->getLabel().c_str())).arg(QString::fromUtf8(fieldName.c_str())).toStdString();

    startRangeJob(button, rangeKnob, [fieldName](const GeoDetail& solved, const Settings& s, const std::atomic<bool>* cancelled, std::array<double, 2>& range) -> bool {
        const std::unique_ptr<SparseTileField> field = solvedScalarField(solved, s.voxelSize, s.velocityVoxelScale, fieldName, cancelled);

        return field && pyroComputeRange(*field, fieldName, range, cancelled); }, missing);
}

void
PyroSolver::startRangeJob(const KnobButtonPtr& button,
                          const KnobDoubleWPtr& rangeKnob,
                          const RangeCompute& compute,
                          const std::string& missing)
{
    if (!button || !rangeKnob.lock()) {
        return;
    }
    cancelBackgroundJob(button.get());
    GeoDetailConstPtr output;
    {
        std::lock_guard<std::mutex> lock(_residentMutex);
        if (_resident) {
            output = _resident->output;
        }
    }
    if (!output || !QCoreApplication::instance()) {
        postMessage(eMessageTypeInfo, missing);

        return;
    }
    const std::shared_ptr<std::atomic<bool>> job = startBackgroundJob(button.get());
    const std::string computing = getScriptName_mt_safe() + ": " + tr("%1: computing the range from the solved frame held in memory.").arg(QString::fromUtf8(button->getLabel().c_str())).toStdString();
    // A warning or error showing outlasts the job rather than being replaced by its progress.
    QString shown;
    int shownType = (int)eMessageTypeInfo;
    if (const NodePtr node = getNode()) {
        node->getPersistentMessage(&shown, &shownType, false);
    }
    if (shown.isEmpty() || (shownType == (int)eMessageTypeInfo)) {
        postMessage(eMessageTypeInfo, computing);
    }
    const Settings settings = readSettings();
    const EffectInstanceWPtr weakSelf = shared_from_this();
    const KnobI* key = button.get();
    // The worker holds no reference to the node, so it neither keeps it alive nor touches it.
    QThreadPool::globalInstance()->start([weakSelf, key, job, output, settings, compute, rangeKnob, computing, missing]() {
        std::array<double, 2> range = { 0., 0. };
        const bool found = compute(*output, settings, job.get(), range);
        if (job->load() || !QCoreApplication::instance()) {
            return;
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [weakSelf, key, job, rangeKnob, found, range, computing, missing]() {
            const EffectInstancePtr self = weakSelf.lock();
            PyroSolver* solver = dynamic_cast<PyroSolver*>(self.get());
            if (solver && !job->load()) {
                solver->finishRangeJob(key, job, rangeKnob, found, range, computing, missing);
            } }, Qt::QueuedConnection);
    });
}

void
PyroSolver::finishRangeJob(const KnobI* button,
                           const std::shared_ptr<std::atomic<bool>>& job,
                           const KnobDoubleWPtr& rangeKnob,
                           bool found,
                           const std::array<double, 2>& range,
                           const std::string& computing,
                           const std::string& missing)
{
    if (!endBackgroundJob(button, job)) {
        return;
    }
    const NodePtr node = getNode();
    if (!node || node->isBeingDestroyed() || !node->isActivated()) {
        return;
    }
    if (!found) {
        postMessage(eMessageTypeInfo, missing);

        return;
    }
    {
        std::lock_guard<std::mutex> lock(_messageMutex);
        if (_posted == computing) {
            refreshLoopMessage(node, eMessageTypeInfo, std::string(), &_posted);
        }
    }
    const KnobDoublePtr knob = rangeKnob.lock();
    if (!knob) {
        return;
    }
    knob->setValue(range[0], ViewSpec::all(), 0);
    knob->setValue(range[1], ViewSpec::all(), 1);
}

PyroSolver::GpuChoice
PyroSolver::chooseGpu(const Settings& s,
                      std::size_t activeVoxels)
{
    GpuChoice choice;
    const bool required = (s.simulationType == ePyroSimulationMinimalGpu) || (s.useGpu == ePyroUseGpuOn);
    // A pyro step is heavy work whose state stays resident on the device, so this is the weight
    // rule's choice for a heavy member: the GPU once the region reaches its minimum size.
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

std::unique_ptr<PyroStepper>
PyroSolver::stepperFrom(const GeoDetailConstPtr& solved,
                        double voxelSize,
                        double velocityVoxelScale,
                        std::string* error,
                        const std::vector<SparseTileCoord>& tiles)
{
    SparseTileField field = pyroMakeField(voxelSize, velocityVoxelScale);
    if (solved) {
        // Wind lives in the velocity background. It must be back before the tiles are laid out and
        // before the first substep grows them, or a resumed windy sim fills entering tiles with 0.
        solved->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            if ((solved->primitiveType(prim) != eGeoPrimitiveVDB) || (geoVDBName(*solved, prim) != kSparseTileVelocityGridName)) {
                return;
            }
            if (const openvdb::Vec3fGrid::ConstPtr vel = openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(geoVDBGrid(*solved, prim))) {
                const openvdb::Vec3f b = vel->background();
                field.setVelocityBackground(SparseTileVec3f { b[0], b[1], b[2] });
            }
        });
    }
    if (!tiles.empty()) {
        try {
            field.setActiveTiles(tiles);
        } catch (const std::invalid_argument& e) {
            if (error) {
                *error = e.what();
            }

            return std::unique_ptr<PyroStepper>();
        }
    }
    if (solved) {
        // The import reads only fields the field already has, so the optional ones a solved frame
        // carries (flame, speed, sourced extras) are added first, with their backgrounds.
        solved->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            if (solved->primitiveType(prim) != eGeoPrimitiveVDB) {
                return;
            }
            const std::string name(geoVDBName(*solved, prim));
            if ((name == kSparseTileVelocityGridName) || (field.scalarFieldIndex(name) >= 0) || (field.vectorFieldIndex(name) >= 0)) {
                return;
            }
            const GeoVDBGridBaseConstPtr& grid = geoVDBGrid(*solved, prim);
            if (const openvdb::FloatGrid::ConstPtr scalar = openvdb::gridConstPtrCast<openvdb::FloatGrid>(grid)) {
                field.addScalarField(name, scalar->background());
            } else if (const openvdb::Vec3fGrid::ConstPtr vector = openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(grid)) {
                const openvdb::Vec3f b = vector->background();
                field.addVectorField(name, SparseTileVec3f { b[0], b[1], b[2] });
            }
        });
        if (!sparseTileImportFromDetail(field, *solved, error)) {
            return std::unique_ptr<PyroStepper>();
        }
    }

    return std::unique_ptr<PyroStepper>(new PyroStepper(std::move(field)));
}

void
PyroSolver::dropPartialFrame(Resident& resident)
{
    // The device buffers go before the hold on the runtime they belong to.
    resident.stepper.reset();
    resident.sideInputs.clear();
    resident.gpuHold.reset();
}

std::unique_ptr<PyroSolver::Resident>
PyroSolver::takeResident(const GeoSimSeries& series,
                         int lastFrame)
{
    // Destroyed after the lock is released: freeing device buffers can wait on the GPU.
    std::unique_ptr<Resident> stale;
    std::lock_guard<std::mutex> lock(_residentMutex);
    if (_resident && _nodeHashKnown && (_resident->series.hash != _nodeHash)) {
        stale = std::move(_resident);
    }
    if (!_resident || !(_resident->series == series) || (_resident->frame > lastFrame)) {
        return std::unique_ptr<Resident>();
    }

    return std::move(_resident);
}

void
PyroSolver::keepResident(std::unique_ptr<Resident> resident)
{
    if (!resident) {
        return;
    }
    // Outside _residentMutex: bringing the hash up to date reports it to onNodeHashChanged.
    const NodePtr node = getNode();
    U64 current = 0;
    const bool upToDate = node && node->getHashValueIfUpToDate(&current);
    std::unique_ptr<Resident> dropped;
    std::lock_guard<std::mutex> lock(_residentMutex);
    // A walk that ran across an edit holds the old series: onNodeHashChanged could not drop it
    // while the walk had it, and it would hold a second field and its device buffers.
    const bool edited = (upToDate && (solveHash() != resident->series.hash)) || (_nodeHashKnown && (_nodeHash != resident->series.hash));
    if (edited) {
        dropped = std::move(resident);
    } else {
        dropped = std::move(_resident);
        _resident = std::move(resident);
    }
}

StatusEnum
PyroSolver::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    const LoopEndCooks::Scope running(&_cooks);
    const std::uint64_t resetGeneration = _resetGeneration.load();
    const Settings s = readSettings();
    const bool caching = s.simulationType != ePyroSimulationMinimalGpu;

    // A time between frames shows the frame before it: the simulation only has whole frames.
    const int frame = (int)std::floor(args.time);
    if (frame < s.startFrame) {
        *outputDetail = std::make_shared<const GeoDetail>();
        postMessage(eMessageTypeInfo, std::string());
        {
            std::lock_guard<std::mutex> lock(_outputMutex);
            _outputKept = false;
            _outputShownAway = false;
            _outputFrame = frame;
        }

        return eStatusOK;
    }

    _simCache->setBudget(s.cacheBytes);
    _simCache->setSpillParent(spillParent());

    GeoSimSeries series;
    series.hash = solveHash();
    series.contextKey = getCurrentRenderContextKey();
    series.view = (int)args.view;
    bool renderedChanged = false;
    {
        std::lock_guard<std::mutex> lock(_outputMutex);
        renderedChanged = (_renderedContextKey != series.contextKey) || (_renderedView != series.view);
        _renderedContextKey = series.contextKey;
        _renderedView = series.view;
    }
    // The checkpoints' identity includes the render context, so which of them are stale may change.
    if (renderedChanged) {
        queueCheckpointStatusRefresh();
    }
    // An edit anywhere above makes a new series; what the old one solved is of no further use. A
    // render started before the edit would forget the new one's instead.
    const NodePtr node = getNode();
    U64 current = 0;
    if (node && node->getHashValueIfUpToDate(&current) && (solveHash() == series.hash)) {
        _simCache->retainHash(series.hash);
        forgetNotesExcept(series.hash);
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
    const auto showKept = [&](const GeoDetailConstPtr& kept) {
        const StatusEnum status = outputFrame(kept, frame, args.view, notesOf(series, frame), outputDetail);
        if (status == eStatusOK) {
            (void)commitOutput(series, resetGeneration, frame, true);
        }

        return status;
    };

    if (const GeoDetailConstPtr kept = findKept()) {
        return showKept(kept);
    }
    const std::shared_ptr<std::timed_mutex> walk = _walks.walkMutex(series);
    std::unique_lock<std::timed_mutex> walking(*walk, std::defer_lock);
    while (!walking.try_lock_for(std::chrono::milliseconds(20))) {
        if (running.editedSinceStart() || aborted() || abortIfSuperseded()) {
            return eStatusFailed;
        }
        if (const GeoDetailConstPtr kept = findKept()) {
            return showKept(kept);
        }
    }
    if (const GeoDetailConstPtr kept = findKept()) {
        return showKept(kept);
    }
    if (_walks.wasCancelledInThisRender()) {
        return _walks.endCancelledRender(errorMessage);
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
        state->frame = s.startFrame - 1;
        if (previous) {
            state->frame = cachedFrom;
            state->output = previous;
        }
    }
    const bool checkpointing = pyroCheckpointsEnabled(s.checkpoints);
    std::vector<std::string> checkpointNotes;
    // What this walk last reported, as posted.
    FrameNotes shown;
    std::vector<SparseTileCoord> resumeTiles;
    if (checkpointing && (state->frame < frame)) {
        const auto stopSearch = [&]() {
            return running.editedSinceStart() || aborted() || abortIfSuperseded();
        };
        const PyroCheckpointSearch search = pyroFindCheckpoint(s.checkpoints, std::max(state->frame + 1, s.startFrame), frame, pyroCheckpointIdentity(series.hash, series.contextKey, series.view), stopSearch);
        if (search.aborted) {
            // A state made here holds no stepper and must not displace the one kept for a later frame.
            if (state->stepper) {
                keepResident(std::move(state));
            }

            return eStatusFailed;
        }
        for (const int ignored : search.mismatched) {
            checkpointNotes.push_back(getScriptName_mt_safe() + ": " + tr("the checkpoint at frame %1 (%2) was saved by another simulation and is ignored.").arg(ignored).arg(QString::fromUtf8(pyroCheckpointPath(s.checkpoints, ignored).c_str())).toStdString());
        }
        for (const std::string& unreadable : search.unreadable) {
            checkpointNotes.push_back(getScriptName_mt_safe() + ": " + tr("a checkpoint could not be read and is ignored: %1").arg(QString::fromUtf8(unreadable.c_str())).toStdString());
        }
        shown.notes = checkpointNotes;
        if (search.found) {
            dropPartialFrame(*state);
            state.reset(new Resident);
            state->series = series;
            state->frame = search.checkpoint.frame;
            state->output = search.checkpoint.solved;
            resumeTiles = search.checkpoint.tiles;
            const QString resumedFrom = QString::fromUtf8(search.checkpoint.path.c_str());
            const std::string resumed = (state->frame < frame)
                ? tr("Resumed from checkpoint frame %1 (%2); solving %3\u2026%4").arg(state->frame).arg(resumedFrom).arg(state->frame + 1).arg(frame).toStdString()
                : tr("Resumed from checkpoint frame %1 (%2)").arg(state->frame).arg(resumedFrom).toStdString();
            checkpointNotes.push_back(getScriptName_mt_safe() + ": " + resumed);
            shown.notes = checkpointNotes;
            noteResumed(series, state->frame);
            rememberNotes(series, state->frame, shown);
            if (caching && !commitOutput(series, resetGeneration, state->frame, true, state->output, !s.cacheSimulation)) {
                return eStatusFailed;
            }
        }
        if (!checkpointNotes.empty()) {
            postMessage(eMessageTypeInfo, geoJoinNotes(checkpointNotes));
        }
    }
    std::string checkpointWarning;
    if (!state->stepper) {
        std::string importError;
        state->stepper = stepperFrom(state->output, s.voxelSize, s.velocityVoxelScale, &importError, resumeTiles);
        if (!state->stepper) {
            return fail(tr("frame %1 could not be read back: %2").arg(state->frame).arg(QString::fromUtf8(importError.c_str())).toStdString(),
                        errorMessage);
        }
    }
    // Every return before a step changes the field leaves it at the last solved frame, which
    // the next walk goes on from rather than solving again from Start Frame.
    const auto stop = [this, &state](StatusEnum status) {
        keepResident(std::move(state));

        return status;
    };

    GeoSolverWalks::Progress progress(&_walks, true);
    const int from = state->frame;
    const int total = frame - from;
    if (total > 2) {
        progress.start(tr("Solving frames %1 to %2 of %3").arg(from + 1).arg(frame).arg(QString::fromUtf8(getScriptName_mt_safe().c_str())).toStdString());
    }
    int solving = from + 1;
    PyroStepHooks hooks;
    hooks.aborted = [&]() {
        // The panel is polled between substeps too, so one heavy frame does not hold up a cancel.
        return running.editedSinceStart() || aborted() || !progress.poll((double)(solving - 1 - from) / (double)total);
    };
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    const AbortableRenderInfoPtr renderInfo = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    if (renderInfo) {
        hooks.abortedOnAnyThread = [renderInfo]() {
            return renderInfo->isAborted();
        };
    }
    for (int h = from + 1; h <= frame; ++h) {
        solving = h;
        if (running.editedSinceStart() || aborted() || abortIfSuperseded()) {
            return stop(eStatusFailed);
        }
        PyroStepSettings step = readStepSettings((double)h);
        step.sourceOnly = h < s.startFrame + s.framesBeforeSolve;
        PyroStepper& stepper = *state->stepper;

        std::vector<PyroChainedMicrosolver> chain;
        std::string chainError;
        if (!pyroCollectMicrosolvers(getNode()->getInput(kForcesInput), (double)h, &chain, &chainError)) {
            return stop(fail(tr("Forces at frame %1: %2").arg(h).arg(QString::fromUtf8(chainError.c_str())).toStdString(), errorMessage));
        }

        const std::size_t activeVoxels = step.bounds.dense ? boxVoxels(step.bounds, s.voxelSize)
                                                           : stepper.field().tileCount() * (std::size_t)kSparseTileVoxels;
        GpuChoice gpu = chooseGpu(s, activeVoxels);
        if (state->gpuHold && (state->gpuHold != gpu.hold)) {
            state->sideInputs.clear();
        }
        stepper.setGpu(gpu.runtime);
        state->gpuHold = gpu.runtime ? gpu.hold : std::shared_ptr<void>();

        std::vector<std::string> missing;
        std::shared_ptr<const std::vector<PyroPreparedSource>> prepared;
        int sourceFrame = h;
        if (pyroSourceFrame(readSourceRange((double)h), h, &sourceFrame)) {
            const auto cachedSources = state->sources.find(sourceFrame);
            if (cachedSources != state->sources.end()) {
                prepared = cachedSources->second;
                missing = state->missing[sourceFrame];
            } else {
                const bool instances = geoKnobValueAt<bool>(_sourceInstances, false, (double)h, ViewSpec::current());
                std::vector<PyroSourceVolume> volumes;
                if (readVolumes(args, sourceFrame, instances, &volumes, errorMessage) != eStatusOK) {
                    return stop(eStatusFailed);
                }
                std::shared_ptr<std::vector<PyroPreparedSource>> made = std::make_shared<std::vector<PyroPreparedSource>>();
                for (const PyroSourceEntry& entry : readSourceEntries((double)h)) {
                    PyroPreparedSource one;
                    std::string prepareError;
                    if (!pyroPrepareSource(stepper.field(), entry, volumes, &one, &missing, &prepareError)) {
                        return stop(fail(tr("a source volume at frame %1 could not be read: %2").arg(sourceFrame).arg(QString::fromUtf8(prepareError.c_str())).toStdString(),
                                         errorMessage));
                    }
                    if (one.ready) {
                        made->push_back(std::move(one));
                    }
                }
                prepared = made;
                if (step.staticBounds) {
                    state->sources[sourceFrame] = prepared;
                    state->missing[sourceFrame] = missing;
                }
            }
        }
        const bool activate = !step.staticBounds;
        hooks.source = nullptr;
        if (prepared && !prepared->empty()) {
            hooks.source = [prepared, activate](SparseTileField& field,
                                                const PyroSubstep& sub) {
                for (const PyroPreparedSource& source : *prepared) {
                    std::string sourceError;
                    if (!pyroApplySource(field, source, sub.dt, activate, &sourceError)) {
                        throw std::runtime_error(sourceError);
                    }
                }
            };
        }

        PyroStepStats stats;
        std::vector<std::string> stepNotes;
        const double secondsPerFrame = (step.framesPerSecond > 0.) ? step.timeScale / step.framesPerSecond : 0.;
        bool chainRan = false;
        bool chainMoves = false;
        bool sideInputAborted = false;
        hooks.makeMicrosolvers = nullptr;
        if (!chain.empty()) {
            hooks.makeMicrosolvers = [&, h](const SparseTileField& field,
                                            const PyroSubstep& sub) {
                std::vector<PyroMicrosolverStepConstPtr> steps;
                chainRan = true;
                for (const PyroChainedMicrosolver& chained : chain) {
                    const std::shared_ptr<const PyroMicrosolverNode>& microsolver = chained.effect;
                    const std::string& name = chained.name;
                    PyroMicrosolverInputs inputs;
                    inputs.secondsPerFrame = secondsPerFrame;
                    inputs.field = &field;
                    inputs.geometry.resize((std::size_t)microsolver->getNInputs());
                    inputs.tiles.resize(inputs.geometry.size());
                    for (const int side : microsolver->sideInputs()) {
                        PyroSideInputTilesConstPtr tiles;
                        std::string sideError;
                        // Bypassed once a frame: the later substeps read what the first one evaluated.
                        const bool byPassCache = args.byPassCache && (sub.index == 0);
                        const std::uint64_t conversions = state->sideInputs.conversionCount();
                        const PyroSideInputStatus status = state->sideInputs.get(microsolver->getInput(side), (double)h, args.view, byPassCache,
                                                                                 getCurrentRenderContext(), field, &tiles, &sideError, hooks.aborted);
                        _sideInputConversions += state->sideInputs.conversionCount() - conversions;
                        if (status == PyroSideInputStatus::eAborted) {
                            sideInputAborted = true;
                            throw std::runtime_error("aborted");
                        }
                        if (status != PyroSideInputStatus::eOk) {
                            throw std::runtime_error(name + ": " + sideError);
                        }
                        if (tiles && tiles->detail()) {
                            inputs.geometry[(std::size_t)side] = tiles->detail();
                            inputs.tiles[(std::size_t)side] = tiles;
                        }
                    }
                    PyroMicrosolverStepConstPtr made;
                    try {
                        made = microsolver->makeStep((double)(sub.frame - 1) + sub.fraction, args.view, inputs);
                    } catch (const std::exception& e) {
                        throw std::runtime_error(name + ": " + e.what());
                    }
                    if (made) {
                        chainMoves = chainMoves || made->startsMotion();
                        const std::string note = made->note(field);
                        const std::string named = name + ": " + note;
                        if (!note.empty() && (std::find(stepNotes.begin(), stepNotes.end(), named) == stepNotes.end())) {
                            stepNotes.push_back(named);
                        }
                    }
                    steps.push_back(made);
                }

                return steps;
            };
        }

        const CollisionSettings collision = readCollisionSettings((double)h);
        std::vector<std::string> colliderNotes;
        hooks.collision = nullptr;
        if (collision.buildMask && getInput(1)) {
            std::vector<PyroColliderFramePtr> colliders;
            const bool deforming = collision.collider.useDeformingGeometry;
            int colliderFrame = h;
            if (pyroSourceFrame(collision.range, h, &colliderFrame)) {
                if (!deforming) {
                    colliderFrame = firstColliderFrame(collision.range, s.startFrame);
                }
                const ColliderKey key = colliderKeyOf(collision.collider);
                if (!state->colliderBuilt || (state->colliderFrame != colliderFrame) || (state->colliderKey != key)) {
                    GeoDetailConstPtr collider;
                    if (readCollisionInput(args, colliderFrame, &collider, errorMessage) != eStatusOK) {
                        return stop(eStatusFailed);
                    }
                    PyroColliderFramePtr built;
                    std::vector<std::string> builtNotes;
                    if (collider) {
                        GeoDetailConstPtr other;
                        double secondsToOther = 0.;
                        int otherFrame = colliderFrame;
                        const bool needsMotion = deforming && (collision.collider.usePointVelocity || collision.collider.useVolumeVelocity);
                        if (needsMotion && otherColliderFrame(collision.range, colliderFrame, &otherFrame)) {
                            if (readCollisionInput(args, otherFrame, &other, errorMessage) != eStatusOK) {
                                return stop(eStatusFailed);
                            }
                            secondsToOther = (double)(otherFrame - colliderFrame) * secondsPerFrame;
                        }
                        std::string buildError;
                        built = state->colliderCache.get(*collider, other.get(), secondsToOther, collision.collider, &builtNotes, &buildError,
                                                         [&]() { return running.editedSinceStart() || aborted(); });
                        if (!buildError.empty()) {
                            if (running.editedSinceStart() || aborted()) {
                                return stop(eStatusFailed);
                            }

                            return stop(fail(tr("the collider at frame %1 could not be built: %2").arg(colliderFrame).arg(QString::fromUtf8(buildError.c_str())).toStdString(),
                                             errorMessage));
                        }
                    }
                    state->colliderBuilt = true;
                    state->colliderFrame = colliderFrame;
                    state->colliderKey = key;
                    state->collider = built;
                    state->colliderNotes = builtNotes;
                }
                colliders.push_back(state->collider);
                colliderNotes = state->colliderNotes;
            }
            // Set for frames with no collider too, so their collision fields are cleared rather than left as they were.
            const PyroCollisionSettings rasterized = collision.collider;
            hooks.collision = [colliders, rasterized](SparseTileField& field,
                                                      const PyroSubstep& /*sub*/) {
                pyroRasterizeCollision(field, colliders, rasterized);
            };
        }

        std::vector<std::string> notes;
        if (!gpu.unavailable.empty()) {
            notes.push_back(getScriptName_mt_safe() + ": " + tr("the GPU is not available (%1): the CPU solves instead.").arg(QString::fromUtf8(gpu.unavailable.c_str())).toStdString());
        } else if (!missing.empty() && getInput(0)) {
            std::string names;
            for (const std::string& name : missing) {
                names += (names.empty() ? "" : ", ") + name;
            }
            notes.push_back(getScriptName_mt_safe() + ": " + tr("Volumes For Sourcing has no volume named %1 at frame %2; the sources reading it are skipped.").arg(QString::fromUtf8(names.c_str())).arg(sourceFrame).toStdString());
        }
        for (const std::string& note : colliderNotes) {
            notes.push_back(getScriptName_mt_safe() + ": " + note);
        }
        notes.insert(notes.end(), checkpointNotes.begin(), checkpointNotes.end());
        const auto postNotes = [&]() {
            std::vector<std::string> all = notes;
            all.insert(all.end(), state->stepNotes.begin(), state->stepNotes.end());
            if (!checkpointWarning.empty()) {
                all.push_back(checkpointWarning);
            }
            shown.notes = std::move(all);
            shown.warning = !gpu.unavailable.empty() || !checkpointWarning.empty() || state->stepWarning;
            postMessage(shown.warning ? eMessageTypeWarning : eMessageTypeInfo, geoJoinNotes(shown.notes));
        };
        postNotes();

        std::string stepError;
        const PyroStepResult result = stepper.step(h, step, hooks, &stats, &stepError);
        state->sideInputs.trim();
        const bool expansionLost = (result == PyroStepResult::eOk) && step.combustion.flame.addExpansion && stats.removedNetDivergence;
        if (expansionLost) {
            stepNotes.push_back(getScriptName_mt_safe() + ": " + tr("Add Expansion at frame %1: the expanding gas has no open side of the domain to leave through, so the pressure solve removed its mean and the expansion is lost. Open a side of the domain.").arg(h).toStdString());
        }
        if ((result == PyroStepResult::eAborted) || ((result == PyroStepResult::eFailed) && sideInputAborted)) {
            if ((result == PyroStepResult::eAborted) && (stats.substeps == 0)) {
                keepResident(std::move(state));
            } else if (!running.editedSinceStart()) {
                // A frame stopped part way leaves a field that is no solved frame. Rebuilding the
                // last solved one from its output is left to the next walk, so the cancel stays
                // fast, and Minimal GPU, which caches nothing, need not solve again from Start Frame.
                dropPartialFrame(*state);
                keepResident(std::move(state));
            }

            return progress.cancelled() ? _walks.endCancelledRender(errorMessage) : eStatusFailed;
        }
        if ((result != PyroStepResult::eOk) || !stepper.syncHost(&stepError)) {
            const StatusEnum failed = fail(tr("frame %1 failed: %2").arg(h).arg(QString::fromUtf8(stepError.c_str())).toStdString(), errorMessage);
            if (!running.editedSinceStart()) {
                dropPartialFrame(*state);
                keepResident(std::move(state));
            }

            return failed;
        }

        const bool solvedOnCpuInstead = stats.cpuMicrosolver >= 0;
        if (solvedOnCpuInstead) {
            const QString name = QString::fromUtf8(chain[(std::size_t)stats.cpuMicrosolver].name.c_str());
            const QString note = stats.cpuReason.empty() ? tr("%1 does not run on the GPU: the CPU solves instead.").arg(name)
                                                         : tr("%1 does not run on the GPU (%2): the CPU solves instead.").arg(name).arg(QString::fromUtf8(stats.cpuReason.c_str()));
            stepNotes.push_back(getScriptName_mt_safe() + ": " + note.toStdString());
        }
        if (!step.sourceOnly && (secondsPerFrame > 0.) && (chain.empty() || chainRan) && !chainMoves && anyTemperature(stepper.field())) {
            stepNotes.push_back(getScriptName_mt_safe() + ": " + tr("Nothing in Forces moves the smoke: connect PyroBuoyancy to make temperature rise.").toStdString());
        }
        state->stepNotes = std::move(stepNotes);
        state->stepWarning = expansionLost;
        postNotes();
        // Before the frame is kept, from when another render may show it.
        rememberNotes(series, h, shown);

        GeoDetailBuilder builder;
        (void)sparseTileExportToDetail(stepper.field(), builder);
        const GeoDetailConstPtr result_detail = std::make_shared<const GeoDetail>(builder.finish());

        ++_solvedFrames;
        if (stepper.usesGpu() && !solvedOnCpuInstead) {
            ++_gpuSolvedFrames;
        }
        if (!commitOutput(series, resetGeneration, h, false, caching ? result_detail : GeoDetailConstPtr(), !s.cacheSimulation)) {
            return eStatusFailed;
        }
        state->frame = h;
        state->output = result_detail;
        if (checkpointing && pyroCheckpointDue(s.checkpoints, s.startFrame, h)) {
            std::string writeError;
            const PyroCheckpointWriteResult written = pyroWriteCheckpoint(s.checkpoints, h, pyroCheckpointIdentity(series.hash, series.contextKey, series.view),
                                                                          *result_detail, pyroCheckpointTiles(stepper.field()), &writeError, hooks.aborted);
            if (written == PyroCheckpointWriteResult::eWritten) {
                (void)pyroPruneCheckpoints(s.checkpoints, h);
                checkpointWarning.clear();
                noteCheckpointWritten(h, pyroCheckpointPath(s.checkpoints, h));
            } else if (written == PyroCheckpointWriteResult::eFailed) {
                checkpointWarning = getScriptName_mt_safe() + ": " + tr("the checkpoint at frame %1 could not be written: %2").arg(h).arg(QString::fromUtf8(writeError.c_str())).toStdString();
                postNotes();
                rememberNotes(series, h, shown);
            }
        }
        if (!progress.solved(h, (double)(h - from) / (double)total)) {
            // Cancelled: the frames solved so far are kept, the one asked for is not output.
            keepResident(std::move(state));

            return _walks.endCancelledRender(errorMessage);
        }
    }
    const GeoDetailConstPtr solved = state->output;
    keepResident(std::move(state));

    return outputFrame(solved, frame, args.view, shown, outputDetail);
} // PyroSolver::renderGeometry

NATRON_NAMESPACE_EXIT
