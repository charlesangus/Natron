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

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroCheckpoint.h"
#include "Engine/Geo/Pyro/PyroCollision.h"
#include "Engine/Geo/Pyro/PyroCombustion.h"
#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Loop/GeoSimCache.h"
#include "Engine/Nodes/Loop/GeoSolverCache.h"
#include "Engine/Nodes/Loop/GeoSolverWalk.h"
#include "Engine/Nodes/Loop/LoopEndCooks.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeKnobRepeat.h"

#define PLUGINID_NATRON_PYROSOLVER "PyroSolver"

#define kPyroSolverParamResetSimulation "resetSimulation"
#define kPyroSolverParamSimulationEpoch "simulationEpoch"
#define kPyroSolverParamStartFrame "startFrame"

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
#define kPyroSolverParamCheckpoints "checkpoints"
#define kPyroSolverParamSaveCheckpoints "saveCheckpoints"
#define kPyroSolverParamCheckpointBaseName "checkpointBaseName"
#define kPyroSolverParamCheckpointFolder "checkpointFolder"
#define kPyroSolverParamCheckpointVersion "checkpointVersion"
#define kPyroSolverParamCheckpointTrailLength "checkpointTrailLength"
#define kPyroSolverParamCheckpointInterval "checkpointInterval"
#define kPyroSolverParamCheckpointStatus "checkpointStatus"

#define kPyroSolverParamLimitMaximumSize "limitMaximumSize"
#define kPyroSolverParamSize "size"
#define kPyroSolverParamCenter "center"
#define kPyroSolverParamPadding "padding"
#define kPyroSolverParamReferenceFields "referenceFields"
#define kPyroSolverParamReferenceThreshold "referenceThreshold"
#define kPyroSolverParamExtraFields "extraFields"
#define kPyroSolverParamAdvection "advection"
#define kPyroSolverParamAdvectionScheme "advectionScheme"
#define kPyroSolverParamAdvectionClampValues "advectionClampValues"
#define kPyroSolverParamAdvectionBlend "advectionBlend"
#define kPyroSolverParamAdvectionTraceMethod "advectionTraceMethod"
#define kPyroSolverParamAdvectionCflCondition "advectionCflCondition"
#define kPyroSolverParamAdvectionLimitSteps "advectionLimitSteps"
#define kPyroSolverParamAdvectionMaxSteps "advectionMaxSteps"
#define kPyroSolverParamAdvectionLimitBatchSize "advectionLimitBatchSize"
#define kPyroSolverParamAdvectionMaxBatchSize "advectionMaxBatchSize"
#define kPyroSolverParamAdvectionExtraFields "advectionExtraFields"
#define kPyroSolverParamUseFieldAdvectionSettingsForVelocity "useFieldAdvectionSettingsForVelocity"
#define kPyroSolverParamVelocityAdvectionScheme "velocityAdvectionScheme"
#define kPyroSolverParamVelocityAdvectionClampValues "velocityAdvectionClampValues"
#define kPyroSolverParamVelocityAdvectionBlend "velocityAdvectionBlend"
#define kPyroSolverParamVelocityAdvectionTraceMethod "velocityAdvectionTraceMethod"
#define kPyroSolverParamVelocityAdvectionCflCondition "velocityAdvectionCflCondition"
#define kPyroSolverParamResizeInFullTiles "resizeInFullTiles"
#define kPyroSolverParamExtrapolateVelocityIntoNewTiles "extrapolateVelocityIntoNewTiles"
#define kPyroSolverParamFalloff "falloff"
#define kPyroSolverParamBlendWidth "blendWidth"
#define kPyroSolverParamExpandByVelocity "expandByVelocity"
#define kPyroSolverParamMinPadding "minPadding"
#define kPyroSolverParamMaxPadding "maxPadding"
#define kPyroSolverParamExpansionRate "expansionRate"
#define kPyroSolverParamTangentialRate "tangentialRate"
#define kPyroSolverParamLimitSourceRange "limitSourceRange"
#define kPyroSolverParamRangeType "rangeType"
#define kPyroSolverParamFrame "frame"
#define kPyroSolverParamSourceFrameRange "sourceFrameRange"
#define kPyroSolverParamCycleLength "cycleLength"
#define kPyroSolverParamSourceInstances "sourceInstances"
#define kPyroSolverParamNumberOfSources "numberOfSources"
#define kPyroSolverSourceGroup "source"
#define kPyroSolverSourceActivation "activation"
#define kPyroSolverSourceOperation "operation"
#define kPyroSolverSourceRank "sourceRank"
#define kPyroSolverSourceVolume "sourceVolume"
#define kPyroSolverSourceTargetField "targetField"
#define kPyroSolverSourceWeight "sourceWeight"
#define kPyroSolverSourceTargetWeight "targetWeight"
#define kPyroSolverSourceScale "sourceScale"
#define kPyroSolverSourceUseTimestep "useTimestep"
#define kPyroSolverSourceAccelerationStrength "accelerationStrength"
#define kPyroSolverSourceDecelerationStrength "decelerationStrength"
#define kPyroSolverSourceDirectionStrength "directionStrength"
#define kPyroSolverSourceUseVectorLength "useVectorLength"
#define kPyroSolverSourceAvoidNegatives "avoidNegatives"
#define kPyroSolverParamLimitCollisionRange "limitCollisionRange"
#define kPyroSolverParamCollisionRangeType "collisionRangeType"
#define kPyroSolverParamCollisionFrame "collisionFrame"
#define kPyroSolverParamCollisionFrameRange "collisionFrameRange"
#define kPyroSolverParamCollisionCycleLength "collisionCycleLength"
#define kPyroSolverParamCollisionType "collisionType"
#define kPyroSolverParamCollisionVoxelSize "collisionVoxelSize"
#define kPyroSolverParamCollisionOffset "collisionOffset"
#define kPyroSolverParamCollisionVelocityScale "collisionVelocityScale"
#define kPyroSolverParamCollisionSdf "collisionSdf"
#define kPyroSolverParamCollisionVelocityVolume "collisionVelocityVolume"
#define kPyroSolverParamCollisionDeformingGeometry "collisionDeformingGeometry"
#define kPyroSolverParamCollisionXGroundPlane "collisionXGroundPlane"
#define kPyroSolverParamCollisionXGroundPlanePosition "collisionXGroundPlanePosition"
#define kPyroSolverParamCollisionYGroundPlane "collisionYGroundPlane"
#define kPyroSolverParamCollisionYGroundPlanePosition "collisionYGroundPlanePosition"
#define kPyroSolverParamCollisionZGroundPlane "collisionZGroundPlane"
#define kPyroSolverParamCollisionZGroundPlanePosition "collisionZGroundPlanePosition"
#define kPyroSolverParamBuildCollisionMask "buildCollisionMask"
#define kPyroSolverParamLimitCollisionBandwidth "limitCollisionBandwidth"
#define kPyroSolverParamCollisionBandwidth "collisionBandwidth"
#define kPyroSolverParamUsePointVelocityForCollisions "usePointVelocityForCollisions"
#define kPyroSolverParamUseVolumeVelocityForCollisions "useVolumeVelocityForCollisions"
#define kPyroSolverParamCollideWithNonSdf "collideWithNonSdf"
#define kPyroSolverParamCorrectCollisions "correctCollisions"
#define kPyroSolverParamFieldsToCorrect "fieldsToCorrect"
#define kPyroSolverParamMinimalGpuSolve "minimalGpuSolve"
#define kPyroSolverParamEnableSparseSolving "enableSparseSolving"
#define kPyroSolverParamQuantizeToMaxSubsteps "quantizeToMaxSubsteps"
#define kPyroSolverParamFramesBeforeSolve "framesBeforeSolve"
#define kPyroSolverParamSingleVCycleForPressureProjection "singleVCycleForPressureProjection"
#define kPyroSolverParamResetRule "resetRule"
#define kPyroSolverParamFieldsToReset "fieldsToReset"
#define kPyroSolverParamEmitDensityFromFlame "emitDensityFromFlame"
#define kPyroSolverParamDensityOperation "densityOperation"
#define kPyroSolverParamDensityEmissionScale "densityEmissionScale"
#define kPyroSolverParamDensityFlameRange "densityFlameRange"
#define kPyroSolverParamComputeDensityFlameRange "computeDensityFlameRange"
#define kPyroSolverParamRemapDensityFlameRange "remapDensityFlameRange"
#define kPyroSolverParamDensityFlameRamp "densityFlameRamp"
#define kPyroSolverParamEmitTemperatureFromFlame "emitTemperatureFromFlame"
#define kPyroSolverParamTemperatureOperation "temperatureOperation"
#define kPyroSolverParamTemperatureStrength "temperatureStrength"
#define kPyroSolverParamTemperatureEmissionScale "temperatureEmissionScale"
#define kPyroSolverParamTemperatureFlameRange "temperatureFlameRange"
#define kPyroSolverParamComputeTemperatureFlameRange "computeTemperatureFlameRange"
#define kPyroSolverParamRemapTemperatureFlameRange "remapTemperatureFlameRange"
#define kPyroSolverParamTemperatureFlameRamp "temperatureFlameRamp"
#define kPyroSolverParamCreateFlameField "createFlameField"
#define kPyroSolverParamFlameLifespan "flameLifespan"
#define kPyroSolverParamAddExpansion "addExpansion"
#define kPyroSolverParamFlameExpansionRate "flameExpansionRate"
#define kPyroSolverParamExpansionFlameRange "expansionFlameRange"
#define kPyroSolverParamRemapExpansionFlameRange "remapExpansionFlameRange"
#define kPyroSolverParamExpansionFlameRamp "expansionFlameRamp"
#define kPyroSolverParamUseDensityControlField "useDensityControlField"
#define kPyroSolverParamDensityControlField "densityControlField"
#define kPyroSolverParamDensityControlRange "densityControlRange"
#define kPyroSolverParamComputeDensityControlRange "computeDensityControlRange"
#define kPyroSolverParamRemapDensityControlField "remapDensityControlField"
#define kPyroSolverParamDensityControlRamp "densityControlRamp"
#define kPyroSolverParamUseTemperatureControlField "useTemperatureControlField"
#define kPyroSolverParamTemperatureControlField "temperatureControlField"
#define kPyroSolverParamTemperatureControlRange "temperatureControlRange"
#define kPyroSolverParamComputeTemperatureControlRange "computeTemperatureControlRange"
#define kPyroSolverParamRemapTemperatureControlField "remapTemperatureControlField"
#define kPyroSolverParamTemperatureControlRamp "temperatureControlRamp"
#define kPyroSolverParamUseExpansionControlField "useExpansionControlField"
#define kPyroSolverParamExpansionControlField "expansionControlField"
#define kPyroSolverParamExpansionControlRange "expansionControlRange"
#define kPyroSolverParamComputeExpansionControlRange "computeExpansionControlRange"
#define kPyroSolverParamRemapExpansionControlField "remapExpansionControlField"
#define kPyroSolverParamExpansionControlRamp "expansionControlRamp"
#define kPyroSolverParamCalculateSpeedField "calculateSpeedField"
#define kPyroSolverParamViscosity "viscosity"
#define kPyroSolverParamFieldsToExport "fieldsToExport"
#define kPyroSolverParamHourglassAmount "hourglassAmount"
#define kPyroSolverParamHourglassScaleByDivergence "hourglassScaleByDivergence"
#define kPyroSolverParamHourglassUseRelativeDivergence "hourglassUseRelativeDivergence"
#define kPyroSolverParamHourglassDivergenceScale "hourglassDivergenceScale"
#define kPyroSolverParamVisualizeFilterStrength "visualizeFilterStrength"
#define kPyroSolverExportGroup "exportField"
#define kPyroSolverExportEnabled "export"
#define kPyroSolverExportField "field"
#define kPyroSolverExportVisualization "visualization"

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

enum PyroExportVisualizationEnum {
    // The grid as solved: a scalar field is a fog volume, which the viewer draws.
    ePyroExportVisualizationSmoke = 0,
    // A scalar field's grid class becomes unknown, so the viewer does not draw it; its values are the same.
    ePyroExportVisualizationInvisible,
};

struct PyroExportField {
    std::string field;
    PyroExportVisualizationEnum visualization = ePyroExportVisualizationSmoke;
};

/**
 * @brief A smoke simulation on a sparse grid of 8^3 tiles. Each frame after Start Frame is solved
 * from the one before: the source volumes are taken in, the bounds follow the smoke, flame burns,
 * the fields are advected, the microsolvers on the Forces input push the velocity and it is made
 * divergence-free. Solved frames are kept as VDB primitives in the node's simulation cache, and
 * the last solved state stays in memory as a tile field, on the GPU when it solved there, so
 * playing forward solves only the next frame.
 **/
class PyroSolver
    : public NativeEffectBase,
      public GeoSolverCache {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Volumes For Sourcing", .kind = eDataKindGeometry, .role = InputRole::Source, .optional = false, .time = InputTime::Any },
        InputSpec { .label = "Volumes Or Geometry For Collision", .kind = eDataKindGeometry, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Forces", .kind = eDataKindNetwork, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PYROSOLVER,
        .label = "PyroSolver",
        .description = "Simulates smoke and fire from source volumes. Each frame after Start Frame is solved from the frame "
                       "before: the Source Volumes list merges VDB primitives of Volumes For Sourcing into the fields "
                       "(by default density and temperature take the larger of their value and the source's), the "
                       "simulated region grows and shrinks with the smoke (Bounds), colliders from Volumes Or Geometry "
                       "For Collision and the ground planes keep the smoke out, flame burns away and emits smoke and "
                       "expansion (Combustion), and the fields are carried by a velocity kept divergence-free. "
                       "Everything else that pushes or shapes the smoke comes from the pyro microsolvers on Forces, "
                       "which run every substep before the pressure projection: without a PyroBuoyancy there, hot "
                       "smoke does not rise. "
                       "Before Start Frame the output is empty; from it, one VDB primitive per field the Export Fields "
                       "list names, density, temperature and vel by default. Solved frames are kept, "
                       "in RAM and then on disk, so playing back or scrubbing does not solve them again; an edit to a "
                       "parameter or an input starts the simulation over.",
        .grouping = PLUGIN_GROUP_PYRO,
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
        int framesBeforeSolve = 0;
        PyroCheckpointSettings checkpoints;
    };

    Settings readSettings() const WARN_UNUSED_RETURN;

    /** @brief The source range, Limit Source Range being on in Minimal GPU whatever its value. */
    PyroSourceRange readSourceRange(double time) const WARN_UNUSED_RETURN;

    /** @brief The Source Volumes list at @p time, in list order. */
    std::vector<PyroSourceEntry> readSourceEntries(double time) const WARN_UNUSED_RETURN;

    /** @brief The Export Fields entries turned on at @p time, in list order, each field once. */
    std::vector<PyroExportField> readExportFields(double time) const WARN_UNUSED_RETURN;

    /** @brief The Combustion page at @p time. */
    PyroCombustionPassSettings readCombustionSettings(double time) const WARN_UNUSED_RETURN;

    /** @brief The Simulation page's Hourglass Filtering group at @p time. */
    PyroHourglassSettings readHourglassSettings(double time) const WARN_UNUSED_RETURN;

    struct CollisionSettings {
        // The collision range, read like the source range but never limited by the simulation type.
        PyroSourceRange range;
        bool buildMask = true;
        // The collision voxel size resolved: 0 on the knob takes Voxel Size.
        PyroCollisionSettings collider;
        PyroGroundPlanes groundPlanes;
        bool correctCollisions = true;
        std::vector<std::string> correctFields;
    };

    /** @brief The Collision page at @p time. */
    CollisionSettings readCollisionSettings(double time) const WARN_UNUSED_RETURN;

    /** @brief The step settings at @p time, with the simulation type's restrictions applied. */
    PyroStepSettings readStepSettings(double time) const WARN_UNUSED_RETURN;

    /** @brief The Advection group at @p time. */
    PyroAdvectSettings readAdvectSettings(double time) const WARN_UNUSED_RETURN;

    void resetSimulation();

    /**
     * @brief Drops the solved frames kept, in RAM and on disk, and the solved state held in memory,
     * without starting the simulation over: the next render goes on from a checkpoint, or else
     * solves again from Start Frame.
     **/
    void forgetSolvedFrames();

    /** @brief Frames solved since the node was created, cached or not. */
    std::uint64_t getSolvedFrameCount() const WARN_UNUSED_RETURN;

    /** @brief Frames solved on the GPU since the node was created. */
    std::uint64_t getGpuSolvedFrameCount() const WARN_UNUSED_RETURN;

    /** @brief Side input details converted onto the simulation's tiles since the node was created. */
    std::uint64_t getSideInputConversionCount() const WARN_UNUSED_RETURN;

    /**
     * @brief Starts a range job for the solved field @p fieldName held in memory; @p range, which
     * may belong to another node, is set later on the main thread, or left with a message posted
     * on this node when there is none or it is empty. Main thread only.
     **/
    void computeFieldRange(const std::string& fieldName,
                           const KnobDoubleWPtr& range,
                           const KnobButtonPtr& button);

    const GeoSimCache& getSimCache() const WARN_UNUSED_RETURN;

    /**
     * @brief The frames kept of the series last rendered, true for those in RAM, false for those
     * spilled to disk.
     **/
    virtual std::map<int, bool> getKeptFrames() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Whether frame, shown now, is one solved before rather than by the render that
     * output it: output from the frames kept or the resident state, or kept and output again
     * from elsewhere.
     **/
    virtual bool outputKeptFrame(int frame) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The checkpoint frame the series last rendered went on from, false when it solved
     * from Start Frame or from frames kept in this session.
     **/
    virtual bool getResumedFrame(int* frame) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The identity checkpoints of the simulation as it is set up now are saved under: the
     * current solve hash under the render context and view of its series output, or else of the
     * series last rendered whatever its hash; under the empty context and the main view before any
     * render.
     **/
    U64 currentCheckpointIdentity() const WARN_UNUSED_RETURN;

    /** @brief The frame of the solved state held in memory to go on from, false when none is. */
    bool getResidentFrame(int* frame) const WARN_UNUSED_RETURN;

    /**
     * @brief A stepper going on from @p solved, the output of a solved frame, or from an empty
     * field when it is null. A non-empty @p tiles is the active set to read @p solved into, which
     * the grids then add to. Null, with @p error set, when @p solved cannot be read back.
     **/
    static std::unique_ptr<PyroStepper> stepperFrom(const GeoDetailConstPtr& solved,
                                                    double voxelSize,
                                                    double velocityVoxelScale,
                                                    std::string* error,
                                                    const std::vector<SparseTileCoord>& tiles = std::vector<SparseTileCoord>()) WARN_UNUSED_RETURN;

private:
    struct Resident;
    struct GpuChoice;

    // A range, its Compute button, the toggle that turns the ramp on and the ramp, as one group.
    struct RemapKnobs {
        KnobDoubleWPtr range;
        KnobButtonWPtr compute;
        KnobBoolWPtr remap;
        KnobParametricWPtr ramp;
    };

    // Use, the field it names and the remap of its value, scaling one output.
    struct ControlKnobs {
        KnobBoolWPtr use;
        KnobStringWPtr field;
        RemapKnobs remap;
    };

    // Leaves @p resident at its last solved frame by dropping the stepper whose field holds part of
    // the next one; a walk taking the resident rebuilds a stepper from its output.
    static void dropPartialFrame(Resident& resident);

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onEffectCreated(bool mayCreateFileDialog, const CreateNodeArgs& args) OVERRIDE FINAL;
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;
    virtual bool needsOrderedFrames() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool pullsInputInRender(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    const RenderContextPtr& context) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool refusesInputNode(int inputNb,
                                  const Node& upstream,
                                  std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;
    virtual void abortCooksStaleAfterEdit() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void initializeSetupKnobs(const KnobPagePtr& page);
    void initializeCheckpointKnobs(const KnobPagePtr& page);
    void initializeBoundsKnobs(const KnobPagePtr& page);
    void initializeSourcingKnobs(const KnobPagePtr& page);
    void initializeCollisionKnobs(const KnobPagePtr& page);
    void initializeAdvancedKnobs(const KnobPagePtr& page);
    void initializeAdvectionKnobs(const KnobPagePtr& page);
    void initializeCombustionKnobs(const KnobPagePtr& page);
    void initializeSimulationKnobs(const KnobPagePtr& page);
    void initializeHourglassKnobs(const KnobPagePtr& page);
    // Adds the knobs of @p group that are named; a null name skips that knob.
    void addRemapKnobs(const KnobPagePtr& page,
                       RemapKnobs& group,
                       const char* rangeName,
                       const char* computeName,
                       const char* remapName,
                       const char* rampName,
                       const std::string& what);
    PyroRemapSettings readRemap(const RemapKnobs& group,
                                double time) const WARN_UNUSED_RETURN;
    void enableRemapKnobs(const RemapKnobs& group,
                          bool enabled);
    // @p scaled says what the control scales, as in "the density emitted from flame".
    void addControlKnobs(const KnobPagePtr& page,
                         ControlKnobs& group,
                         const char* useName,
                         const char* fieldName,
                         const char* rangeName,
                         const char* computeName,
                         const char* remapName,
                         const char* rampName,
                         const std::string& scaled);
    PyroControlSettings readControl(const ControlKnobs& group,
                                    double time) const WARN_UNUSED_RETURN;
    void enableControlKnobs(const ControlKnobs& group,
                            bool outputOn);
    using RangeCompute = std::function<bool(const GeoDetail& solved,
                                            const Settings& settings,
                                            const std::atomic<bool>* cancelled,
                                            std::array<double, 2>& range)>;
    // Background jobs, keyed by the knob that started them, main thread only: starting one cancels
    // the job of its key still running, and only the latest job of a key may end.
    void cancelBackgroundJobs();
    void cancelBackgroundJob(const KnobI* key);
    std::shared_ptr<std::atomic<bool>> startBackgroundJob(const KnobI* key) WARN_UNUSED_RETURN;
    bool endBackgroundJob(const KnobI* key,
                          const std::shared_ptr<std::atomic<bool>>& job) WARN_UNUSED_RETURN;
    // Runs @p compute on the solved frame held in memory on a worker, superseding the job last
    // started from @p button, and sets @p rangeKnob from it on the main thread. Posts @p missing
    // and keeps the range when no frame is held or @p compute finds nothing.
    void startRangeJob(const KnobButtonPtr& button,
                       const KnobDoubleWPtr& rangeKnob,
                       const RangeCompute& compute,
                       const std::string& missing);
    void finishRangeJob(const KnobI* button,
                        const std::shared_ptr<std::atomic<bool>>& job,
                        const KnobDoubleWPtr& rangeKnob,
                        bool found,
                        const std::array<double, 2>& range,
                        const std::string& computing,
                        const std::string& missing);
    static RepeatedBlockSpec sourceSpec();
    static RepeatedBlockSpec exportSpec();
    void refreshEnabledKnobs();
    void refreshSourceKnobs(int block);

    void postMessage(MessageTypeEnum type,
                     const std::string& message);

    // Sets Checkpoint Status from the last checkpoint written and the files on disk, each matched
    // against currentCheckpointIdentity(), listing the folder on a worker. Main thread only.
    void refreshCheckpointStatus();
    // Has the main thread refresh Checkpoint Status, coalescing requests made before it does. MT-safe.
    void queueCheckpointStatusRefresh();
    // Records the checkpoint just written and has the main thread refresh Checkpoint Status. MT-safe.
    void noteCheckpointWritten(int frame,
                               const std::string& path);
    void noteResumed(const GeoSimSeries& series,
                     int frame);
    void forgetResumed();
    StatusEnum fail(const std::string& message,
                    std::string* errorMessage);

    // The exported fields of the solved state @p solved, then those of @p guides it holds, and an
    // info message naming the exported fields it lacks.
    GeoDetailConstPtr exportOutput(const GeoDetailConstPtr& solved,
                                   int frame,
                                   const std::vector<std::string>& guides,
                                   std::string* note) const;

    // What solving a frame reported.
    struct FrameNotes {
        std::vector<std::string> notes;
        bool warning = false;
    };

    // The guide fields the Forces chain's Export Guide Field toggles name at @p frame. They come from
    // the knobs, which the solve hash covers, so a frame read back from the cache or a checkpoint
    // outputs the same guides as one just solved.
    std::vector<std::string> guideFieldsAt(int frame,
                                           ViewIdx view) const WARN_UNUSED_RETURN;

    // Outputs the exported fields and guides of solved frame @p frame of @p solved, never null, and
    // posts @p notes with the missing export fields, or clears the message posted when there are neither.
    StatusEnum outputFrame(const GeoDetailConstPtr& solved,
                           int frame,
                           ViewIdx view,
                           const FrameNotes& notes,
                           GeoDetailConstPtr* outputDetail);

    // The hash a solved series is kept under: the render hash's ingredients without the Output
    // controls, so editing them exports the cached frames again instead of solving them.
    U64 solveHash() const WARN_UNUSED_RETURN;

    // The VDB primitives of Volumes For Sourcing at @p frame, copied to its instance points under
    // Source Instances.
    StatusEnum readVolumes(const GeoRenderActionArgs& args,
                           int frame,
                           bool instances,
                           std::vector<PyroSourceVolume>* volumes,
                           std::string* errorMessage);

    // Volumes Or Geometry For Collision at @p frame; null when nothing is connected.
    StatusEnum readCollisionInput(const GeoRenderActionArgs& args,
                                  int frame,
                                  GeoDetailConstPtr* detail,
                                  std::string* errorMessage);

    GpuChoice chooseGpu(const Settings& s,
                        std::size_t activeVoxels);

    std::unique_ptr<Resident> takeResident(const GeoSimSeries& series,
                                           int lastFrame);
    void keepResident(std::unique_ptr<Resident> resident);

    KnobButtonWPtr _resetSimulation;
    KnobIntWPtr _simulationEpoch;
    KnobIntWPtr _startFrame;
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
    KnobBoolWPtr _saveCheckpoints;
    KnobStringWPtr _checkpointBaseName;
    KnobPathWPtr _checkpointFolder;
    KnobIntWPtr _checkpointVersion;
    KnobIntWPtr _checkpointTrailLength;
    KnobIntWPtr _checkpointInterval;
    KnobStringWPtr _checkpointStatus;

    struct AdvectSchemeKnobs {
        KnobChoiceWPtr scheme;
        KnobChoiceWPtr clampValues;
        KnobDoubleWPtr blend;
        KnobChoiceWPtr traceMethod;
        KnobDoubleWPtr cflCondition;
    };
    void addAdvectSchemeKnobs(const KnobPagePtr& page,
                              const KnobGroupPtr& group,
                              AdvectSchemeKnobs& knobs,
                              const char* prefix,
                              const PyroAdvectSchemeSettings& defaults);
    PyroAdvectSchemeSettings readAdvectScheme(const AdvectSchemeKnobs& knobs,
                                              const PyroAdvectSchemeSettings& fallback,
                                              double time) const WARN_UNUSED_RETURN;
    AdvectSchemeKnobs _fieldAdvection;
    AdvectSchemeKnobs _velocityAdvection;
    KnobBoolWPtr _advectionLimitSteps;
    KnobIntWPtr _advectionMaxSteps;
    KnobBoolWPtr _advectionLimitBatchSize;
    KnobIntWPtr _advectionMaxBatchSize;
    KnobStringWPtr _advectionExtraFields;
    KnobBoolWPtr _useFieldAdvectionSettingsForVelocity;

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
    KnobBoolWPtr _limitSourceRange;
    KnobChoiceWPtr _rangeType;
    KnobIntWPtr _frame;
    KnobIntWPtr _sourceFrameRange;
    KnobIntWPtr _cycleLength;
    KnobBoolWPtr _sourceInstances;

    KnobBoolWPtr _limitCollisionRange;
    KnobChoiceWPtr _collisionRangeType;
    KnobIntWPtr _collisionFrame;
    KnobIntWPtr _collisionFrameRange;
    KnobIntWPtr _collisionCycleLength;
    KnobChoiceWPtr _collisionType;
    KnobDoubleWPtr _collisionVoxelSize;
    KnobDoubleWPtr _collisionOffset;
    KnobDoubleWPtr _collisionVelocityScale;
    KnobStringWPtr _collisionSdf;
    KnobStringWPtr _collisionVelocityVolume;
    KnobBoolWPtr _collisionDeformingGeometry;
    std::array<KnobChoiceWPtr, 3> _groundPlane;
    std::array<KnobDoubleWPtr, 3> _groundPlanePosition;
    KnobBoolWPtr _buildCollisionMask;
    KnobBoolWPtr _limitCollisionBandwidth;
    KnobDoubleWPtr _collisionBandwidth;
    KnobBoolWPtr _usePointVelocityForCollisions;
    KnobBoolWPtr _useVolumeVelocityForCollisions;
    KnobBoolWPtr _collideWithNonSdf;
    KnobBoolWPtr _correctCollisions;
    KnobStringWPtr _fieldsToCorrect;
    NativeKnobRepeat _sources;
    KnobBoolWPtr _minimalGpuSolve;
    KnobBoolWPtr _enableSparseSolving;
    KnobBoolWPtr _quantizeToMaxSubsteps;
    KnobIntWPtr _framesBeforeSolve;
    KnobBoolWPtr _singleVCycleForPressureProjection;
    KnobChoiceWPtr _resetRule;
    KnobStringWPtr _fieldsToReset;
    KnobBoolWPtr _emitDensityFromFlame;
    KnobChoiceWPtr _densityOperation;
    KnobDoubleWPtr _densityEmissionScale;
    RemapKnobs _densityFlame;
    ControlKnobs _densityControl;
    KnobBoolWPtr _emitTemperatureFromFlame;
    KnobChoiceWPtr _temperatureOperation;
    KnobDoubleWPtr _temperatureStrength;
    KnobDoubleWPtr _temperatureEmissionScale;
    RemapKnobs _temperatureFlame;
    ControlKnobs _temperatureControl;
    KnobBoolWPtr _createFlameField;
    KnobDoubleWPtr _flameLifespan;
    KnobBoolWPtr _addExpansion;
    KnobDoubleWPtr _flameExpansionRate;
    RemapKnobs _expansionFlame;
    ControlKnobs _expansionControl;
    KnobBoolWPtr _calculateSpeedField;
    KnobDoubleWPtr _viscosity;
    KnobDoubleWPtr _hourglassAmount;
    KnobBoolWPtr _hourglassScaleByDivergence;
    KnobBoolWPtr _hourglassUseRelativeDivergence;
    KnobDoubleWPtr _hourglassDivergenceScale;
    KnobBoolWPtr _visualizeFilterStrength;
    NativeKnobRepeat _exports;

    LoopEndCooks _cooks { this };

    std::mutex _messageMutex;
    std::string _posted;
    MessageTypeEnum _postedType = eMessageTypeInfo;

    // Bumped by Reset Simulation; a walk started before it commits nothing.
    std::atomic<std::uint64_t> _resetGeneration { 0 };
    std::atomic<std::uint64_t> _solvedFrames { 0 };
    std::atomic<std::uint64_t> _gpuSolvedFrames { 0 };
    std::atomic<std::uint64_t> _sideInputConversions { 0 };

    std::unique_ptr<GeoSimCache> _simCache;

    /**
     * @brief Inserts solved into the cache, when given, and records frame of series as the one
     * output; false, doing neither, when an edit or a reset since resetGeneration was read left
     * series stale.
     **/
    bool commitOutput(const GeoSimSeries& series,
                      std::uint64_t resetGeneration,
                      int frame,
                      bool kept,
                      const GeoDetailConstPtr& solved = GeoDetailConstPtr(),
                      bool retainOnlySolved = false);

    // Held across invalidating the cache and committing to it, so a solve that finishes during an
    // edit or a reset either has its frame removed by it or sees its series stale and commits none.
    std::mutex _commitMutex;
    // The simulation hash before the last reset: no later hash equals it, but until the hash is next
    // computed it is still the one reported.
    U64 _resetFromHash = 0;
    bool _resetFromHashKnown = false;

    mutable std::mutex _outputMutex;
    GeoSimSeries _outputSeries;
    int _outputFrame = 0;
    bool _outputKept = false;
    bool _hasOutput = false;
    // Set once another frame is shown after _outputFrame was output: the engine's geometry cache
    // can show _outputFrame again without asking this node, and it is then a kept frame.
    mutable bool _outputShownAway = false;
    // The render context key and view of the series last rendered, which checkpoints of a new
    // solve hash are listed under before a series of that hash is output.
    U64 _renderedContextKey = 0;
    int _renderedView = 0;
    // The checkpoint frame _resumeSeries last went on from; shown only while it is the series output.
    GeoSimSeries _resumeSeries;
    int _resumeFrame = 0;
    bool _hasResume = false;

    std::mutex _checkpointStatusMutex;
    PyroCheckpointWritten _lastCheckpoint;
    // One queued refresh covers every checkpoint written before the main thread gets to it.
    std::atomic<bool> _checkpointStatusQueued { false };

    // The notes of the frames solved, which showing a kept frame posts again. Kept apart from the
    // solved frames because a walk holds the resident state, and the cache only details.
    void rememberNotes(const GeoSimSeries& series,
                       int frame,
                       const FrameNotes& notes);
    FrameNotes notesOf(const GeoSimSeries& series,
                       int frame) const WARN_UNUSED_RETURN;
    void forgetNotesExcept(U64 hash);
    mutable std::mutex _frameNotesMutex;
    std::map<GeoSimSeries, std::map<int, FrameNotes>> _frameNotes;

    // The cancel flag of the background job running for each key; main thread only.
    std::map<const KnobI*, std::shared_ptr<std::atomic<bool>>> _backgroundJobs;

    // The cache holds only details; the solved state a walk can go on from without converting VDB
    // primitives back, and the GPU buffers holding it, live here.
    mutable std::mutex _residentMutex;
    std::unique_ptr<Resident> _resident;
    // The simulation hash as of the node hash last reported, against which a walk's state is kept
    // or dropped; the Output knobs leave it unchanged.
    U64 _nodeHash = 0;
    bool _nodeHashKnown = false;

    GeoSolverWalks _walks { this };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroSolver_h
