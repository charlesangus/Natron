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

#ifndef Engine_Nodes_Pyro_PyroSolver_h
#define Engine_Nodes_Pyro_PyroSolver_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Loop/GeoSimCache.h"
#include "Engine/Nodes/Loop/LoopEndCooks.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_PYROSOLVER "PyroSolver"

#define kPyroSolverParamResetSimulation "resetSimulation"
#define kPyroSolverParamStartFrame "startFrame"
#define kPyroSolverParamQuickSetups "quickSetups"

#define kPyroSolverParamVoxelSize "voxelSize"
#define kPyroSolverParamVelocityVoxelScale "velocityVoxelScale"
#define kPyroSolverParamTimeScale "timeScale"
#define kPyroSolverParamSimulationType "simulationType"
#define kPyroSolverParamUseGpu "useGpu"
#define kPyroSolverParamGlobalSubsteps "globalSubsteps"
#define kPyroSolverParamMaxSubsteps "maxSubsteps"
#define kPyroSolverParamCflCondition "cflCondition"
#define kPyroSolverParamAdvectionReflection "advectionReflection"
#define kPyroSolverParamReflectionAmount "reflectionAmount"
#define kPyroSolverParamCacheSimulation "cacheSimulation"
#define kPyroSolverParamCacheMemory "cacheMemory"

#define kPyroSolverParamLimitMaximumSize "limitMaximumSize"
#define kPyroSolverParamSize "size"
#define kPyroSolverParamCenter "center"
#define kPyroSolverParamPadding "padding"
#define kPyroSolverParamReferenceFields "referenceFields"
#define kPyroSolverParamReferenceThreshold "referenceThreshold"
#define kPyroSolverParamExtraFields "extraFields"
#define kPyroSolverParamResizeInFullTiles "resizeInFullTiles"
#define kPyroSolverParamExtrapolateVelocityIntoNewTiles "extrapolateVelocityIntoNewTiles"
#define kPyroSolverParamFalloff "falloff"
#define kPyroSolverParamBlendWidth "blendWidth"
#define kPyroSolverParamExpandByVelocity "expandByVelocity"
#define kPyroSolverParamMinPadding "minPadding"
#define kPyroSolverParamMaxPadding "maxPadding"
#define kPyroSolverParamExpansionRate "expansionRate"
#define kPyroSolverParamTangentialRate "tangentialRate"

#define kPyroSolverDefaultCacheMemoryMB 4096

NATRON_NAMESPACE_ENTER

enum PyroSimulationTypeEnum {
    ePyroSimulationSparse = 0,
    ePyroSimulationDense,
    ePyroSimulationMinimalGpu,
};

enum PyroUseGpuEnum {
    ePyroUseGpuAuto = 0,
    ePyroUseGpuOn,
    ePyroUseGpuOff,
};

/**
 * @brief A smoke simulation on a sparse grid of 8^3 tiles. Each frame after Start Frame is solved
 * from the one before: the source volumes are taken in, the bounds follow the smoke, then the
 * fields are advected and the velocity is made divergence-free. Solved frames are kept as VDB
 * primitives in the node's simulation cache, and the last solved state stays in memory as a tile
 * field, on the GPU when it solved there, so playing forward solves only the next frame.
 **/
class PyroSolver
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Volumes For Sourcing", .kind = eDataKindGeometry, .role = InputRole::Source, .optional = false, .time = InputTime::Any },
        InputSpec { .label = "Volumes Or Geometry For Collision", .kind = eDataKindGeometry, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PYROSOLVER,
        .label = "PyroSolver",
        .description = "Simulates smoke from source volumes. Each frame after Start Frame is solved from the frame "
                       "before: the VDB primitives of Volumes For Sourcing named density or temperature raise those "
                       "fields to their values, the simulated region grows and shrinks with the smoke (Bounds), and "
                       "the fields are carried by a velocity kept divergence-free. Before Start Frame the output is "
                       "empty; from it, one VDB primitive per field (density, temperature, vel). Solved frames are kept, "
                       "in RAM and then on disk, so playing back or scrubbing does not solve them again; an edit to a "
                       "parameter or an input starts the simulation over.",
        .grouping = PLUGIN_GROUP_VDB_PYRO,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroSolver(node);
    }

    explicit PyroSolver(NodePtr node);
    virtual ~PyroSolver();

    struct Settings {
        int startFrame = 1;
        PyroSimulationTypeEnum simulationType = ePyroSimulationSparse;
        PyroUseGpuEnum useGpu = ePyroUseGpuAuto;
        double voxelSize = 0.1;
        double velocityVoxelScale = 1.;
        bool cacheSimulation = true;
        std::size_t cacheBytes = 0;
    };

    Settings readSettings() const WARN_UNUSED_RETURN;

    /** @brief The step settings at @p time, with the simulation type's restrictions applied. */
    PyroStepSettings readStepSettings(double time) const WARN_UNUSED_RETURN;

    void resetSimulation();

    /** @brief Frames solved since the node was created, cached or not. */
    std::uint64_t getSolvedFrameCount() const WARN_UNUSED_RETURN;

    /** @brief Frames solved on the GPU since the node was created. */
    std::uint64_t getGpuSolvedFrameCount() const WARN_UNUSED_RETURN;

    const GeoSimCache& getSimCache() const WARN_UNUSED_RETURN;

private:
    struct Resident;
    struct GpuChoice;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool needsOrderedFrames() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool pullsInputInRender(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    const RenderContextPtr& context) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;
    virtual void abortCooksStaleAfterEdit() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void initializeSetupKnobs(const KnobPagePtr& page);
    void initializeBoundsKnobs(const KnobPagePtr& page);
    void refreshEnabledKnobs();

    void postMessage(MessageTypeEnum type,
                     const std::string& message);
    StatusEnum fail(const std::string& message,
                    std::string* errorMessage);

    // The source volumes at @p frame on @p like's lattice.
    StatusEnum readSources(const GeoRenderActionArgs& args,
                           int frame,
                           const SparseTileField& like,
                           SparseTileField* sources,
                           std::string* errorMessage);

    GpuChoice chooseGpu(const Settings& s,
                        std::size_t activeVoxels);

    std::unique_ptr<Resident> takeResident(const GeoSimSeries& series,
                                           int lastFrame);
    void keepResident(std::unique_ptr<Resident> resident);

    std::shared_ptr<std::timed_mutex> walkMutex(const GeoSimSeries& series);

    KnobButtonWPtr _resetSimulation;
    KnobIntWPtr _startFrame;
    KnobChoiceWPtr _quickSetups;

    KnobDoubleWPtr _voxelSize;
    KnobDoubleWPtr _velocityVoxelScale;
    KnobDoubleWPtr _timeScale;
    KnobChoiceWPtr _simulationType;
    KnobChoiceWPtr _useGpu;
    KnobIntWPtr _globalSubsteps;
    KnobIntWPtr _maxSubsteps;
    KnobDoubleWPtr _cflCondition;
    KnobChoiceWPtr _advectionReflection;
    KnobDoubleWPtr _reflectionAmount;
    KnobBoolWPtr _cacheSimulation;
    KnobIntWPtr _cacheMemory;

    KnobBoolWPtr _limitMaximumSize;
    KnobDoubleWPtr _size;
    KnobDoubleWPtr _center;
    KnobDoubleWPtr _padding;
    KnobStringWPtr _referenceFields;
    KnobDoubleWPtr _referenceThreshold;
    KnobStringWPtr _extraFields;
    KnobBoolWPtr _resizeInFullTiles;
    KnobBoolWPtr _extrapolateVelocityIntoNewTiles;
    KnobDoubleWPtr _falloff;
    KnobDoubleWPtr _blendWidth;
    KnobBoolWPtr _expandByVelocity;
    KnobDoubleWPtr _minPadding;
    KnobDoubleWPtr _maxPadding;
    KnobDoubleWPtr _expansionRate;
    KnobDoubleWPtr _tangentialRate;

    LoopEndCooks _cooks { this };

    std::mutex _messageMutex;
    std::string _posted;
    MessageTypeEnum _postedType = eMessageTypeInfo;

    // Bumped by Reset Simulation, which changes no hashed knob.
    std::atomic<std::uint64_t> _resetGeneration { 0 };
    std::atomic<std::uint64_t> _solvedFrames { 0 };
    std::atomic<std::uint64_t> _gpuSolvedFrames { 0 };

    std::unique_ptr<GeoSimCache> _simCache;

    // The cache holds only details; the solved state a walk can go on from without converting VDB
    // primitives back, and the GPU buffers holding it, live here.
    std::mutex _residentMutex;
    std::unique_ptr<Resident> _resident;

    std::mutex _walksMutex;
    std::map<GeoSimSeries, std::shared_ptr<std::timed_mutex>> _walks;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroSolver_h
